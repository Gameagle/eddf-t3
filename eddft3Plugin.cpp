#include "pch.h"
#include "eddft3Plugin.h"

#include <regex>
#include <algorithm>
#include <cctype>
#include <ranges>
#include <charconv>
#include <format>
#include <fstream>
#include <filesystem>

eddft3::eddft3Plugin::eddft3Plugin() : EuroScopePlugIn::CPlugIn(EuroScopePlugIn::COMPATIBILITY_CODE,
	eddft3::pluginName.c_str(),
	eddft3::pluginVersion.c_str(),
	eddft3::pluginAuthor.c_str(),
	eddft3::pluginCopyright.c_str())
{
	RegisterTagItemType("RWY Hint", TAG_ITEM_DFT3_HINT);
	RegisterTagItemFunction("RWY Hint Acknowledge", TAG_FUNC_DFT3_HINT_ACK);
	DisplayUserMessage("Message", "eddft3", std::string("Version: " + pluginVersion + " loaded.").c_str(), true, true, true, false, false);

	eddfPosition = getEddfPosition();
	colorOk = getColorFromSettings("ok");
	colorWarn = getColorFromSettings("warn");
	colorCaution = getColorFromSettings("caution");

	try
	{
		this->loadConfig();
	}
	catch (const std::exception& e)
	{
		DisplayUserMessage("Message", "eddft3", (std::string("Error while loading config: ") + e.what()).c_str(), true, true, true, false, false);
	}
}

eddft3::eddft3Plugin::~eddft3Plugin()
{
	DisplayUserMessage("Message", "eddft3", "Unloaded successfully", true, true, true, false, false);
}

EuroScopePlugIn::CPosition eddft3::eddft3Plugin::getEddfPosition()
{
	EuroScopePlugIn::CPosition pos;

	for (EuroScopePlugIn::CSectorElement airport = this->SectorFileElementSelectFirst(EuroScopePlugIn::SECTOR_ELEMENT_AIRPORT);
		airport.IsValid();
		airport = this->SectorFileElementSelectNext(airport, EuroScopePlugIn::SECTOR_ELEMENT_AIRPORT))
	{
		eddft3::Logger::log("Checking airport: " + std::string(airport.GetName()));

		if (airport.GetName() == std::string("EDDF"))
		{
			airport.GetPosition(&pos, 0);

			eddft3::Logger::log("EDDF position found: " + std::to_string(pos.m_Latitude) + ", " + std::to_string(pos.m_Longitude));
			break;
		}
	}
	return pos;
}

eddft3::color eddft3::eddft3Plugin::getColorFromSettings(const std::string_view& colorType)
{
	std::string setting;
	try
	{
		if (colorType == "ok")
		{
			if (const char* tmpColor = this->GetDataFromSettings("okColor"); tmpColor != nullptr)
				setting = tmpColor;
			else setting = "000.255.000"; // default bright green
		}
		else if (colorType == "warn")
		{
			if (const char* tmpColor = this->GetDataFromSettings("warnColor"); tmpColor != nullptr)
				setting = tmpColor;
			else setting = "255.255.000"; // default yellow
		}
		else if (colorType == "caution")
		{
			if (const char* tmpColor = this->GetDataFromSettings("cautionColor"); tmpColor != nullptr)
				setting = tmpColor;
			else setting = "255.000.000"; // default red
		}
		else
		{
			eddft3::Logger::log("Invalid color type requested: " + std::string(colorType));
			return { 0,0,0 };
		}
	}
	catch (const std::exception& e)
	{
		eddft3::Logger::log("Error retrieving color setting for " + std::string(colorType) + ": " + e.what());
		return { 0,0,0 };
	}
	

	color settingColor{ 0,0,0 };
	static const std::regex pattern(R"(^\d{3}\.\d{3}\.\d{3}$)");

	if (std::regex_match(setting, pattern))
	{
		auto parts = setting | std::ranges::views::split('.');

		int idx = 0;
		for (auto part : parts)
		{
			int value = 0;
			auto first = &*part.begin();
			auto last = first + std::ranges::distance(part);

			auto [_, ec] = std::from_chars(first, last, value);

			if (ec == std::errc{} && value >= 0 && value <= 255)
			{
				if (idx == 0) settingColor.r = (uint8_t)value;
				if (idx == 1) settingColor.g = (uint8_t)value;
				if (idx == 2) settingColor.b = (uint8_t)value;
			}
			idx++;
		}
	}
	else eddft3::Logger::log("Invalid color setting format. Expected format: RRR.GGG.BBB (e.g. 255.000.000 for red). Current value: " + setting);

	eddft3::Logger::log("Color for " + std::string(colorType) + " set to: " + std::to_string(settingColor.r) + ":" + std::to_string(settingColor.g) + ":" + std::to_string(settingColor.b));
	return settingColor;
}

bool eddft3::eddft3Plugin::isSouthApp(const std::string_view& last)
{
	std::string_view ownFac(ControllerMyself().GetCallsign());
	// static const std::regex starPattern(R"([BC](?=/|$))");
	// bool starMatch = std::regex_match(last.begin(), last.end(), starPattern);

	if (ownFac.ends_with("APP") || ownFac.ends_with("TWR")) // #note: consider extracting TWR
	{
		eddft3::Logger::log("[APP/TWR] Checking last part (should contain rwy): " + std::string(last));
		return last.ends_with("25L") || last.ends_with("07R");
	}
	if (ownFac.ends_with("CTR"))
	{
		size_t slashPos = last.find('/');
		std::string_view star = last.substr(0, slashPos);

		if (!this->activeAppAtc.empty())
		{
			eddft3::Logger::log("[CTR] Active APP controllers: " + std::to_string(this->activeAppAtc.size()) + ". Checking STAR: " + std::string(star));
			return star.ends_with('B') || star.ends_with('C');
		}
		eddft3::Logger::log("[CTR] No active APP controllers found. Checking last part: " + std::string(last));
		return (star.ends_with('B') || star.ends_with('C')) && (last.ends_with("25L") || last.ends_with("07R")); // top-down
	}
	
	return false; // default - fallback
}

namespace // anonymous - private helper for loadConfig()
{
	// dll path has to be determined to be able to use a relative path for eddft3.conf

	std::filesystem::path getPluginDir()
	{
		// returns an empty path if the dll location cannot be determined - callers must treat that as an error
		// (an empty path would otherwise resolve relative to EuroScope's working directory)
		HMODULE hModule = nullptr;

		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&getPluginDir), &hModule))
		{
			return {};
		}

		// wide API + growing buffer: handles non-ANSI characters and paths longer than MAX_PATH
		std::wstring path(MAX_PATH, L'\0');

		for (int attempt = 0; attempt < 8; ++attempt)
		{
			DWORD length = GetModuleFileNameW(hModule, path.data(), static_cast<DWORD>(path.size()));

			if (length == 0) return {};

			if (length < path.size())
			{
				path.resize(length);
				return std::filesystem::path(path).parent_path();
			}

			path.resize(path.size() * 2); // truncated -> retry with a bigger buffer
		}

		return {};
	}

	// path -> printable string; never throws (non-representable characters would throw in path::string())
	std::string pathToDisplay(const std::filesystem::path& p)
	{
		try
		{
			return p.string();
		}
		catch (...)
		{
			return "<path with unsupported characters>";
		}
	}
}

void eddft3::eddft3Plugin::loadConfig()
{
	// there are deliberately no default values: without a complete config the hints stay disabled (configValid == false)
	this->configValid = false;
	this->southOps.clear();
	this->acftAllRwys.clear();

	auto report = [this](const std::string& msg)
		{
			eddft3::Logger::log("[config] " + msg);
			DisplayUserMessage("Message", "eddft3", msg.c_str(), true, true, true, false, false);
		};

	const std::filesystem::path pluginDir = getPluginDir();

	if (pluginDir.empty())
	{
		report("Could not determine the plugin location, eddft3.conf not loaded. Hints are disabled.");
		return;
	}

	const std::filesystem::path configPath = pluginDir / "eddft3.conf";
	std::ifstream config(configPath);

	if (!config.is_open())
	{
		report("Config file not found: " + pathToDisplay(configPath) + ". Hints are disabled.");
		return;
	}

	enum class Section { None, SouthOps, AllRwys, Unknown };

	std::string line;
	Section section = Section::None;
	bool seenSouthOps = false;
	bool seenAllRwys = false;
	bool isFirstLine = true;
	size_t lineNo = 0;
	size_t ignored = 0;
	constexpr size_t maxReported = 5; // do not flood the message window on a badly broken file
	constexpr size_t maxEntryLen = 8; // longest valid entry is an ICAO aircraft type (4) / operator (3) - anything else is garbage
	static const std::regex validChars(R"(^[A-Za-z0-9]+$)");

	auto ignoreLine = [&](const std::string& why, const std::string& content)
		{
			++ignored;
			std::string shown = content.substr(0, 20) + (content.size() > 20 ? "..." : "");
			std::string msg = std::format("eddft3.conf line {}: {} ('{}') - ignored.", lineNo, why, shown);
			if (ignored <= maxReported) report(msg);
			else eddft3::Logger::log("[config] " + msg);
		};

	while (std::getline(config, line))
	{
		++lineNo;
		// strip UTF-8 BOM (added by some editors) and surrounding whitespace / CR
		if (isFirstLine && line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
		isFirstLine = false;
		line.erase(line.find_last_not_of(" \t\r") + 1);
		line.erase(0, line.find_first_not_of(" \t"));

		if (line.empty()) continue;

		if (line.starts_with("["))
		{
			if (line == "[SouthOps]") { section = Section::SouthOps; seenSouthOps = true; }
			else if (line == "[AllRwys]") { section = Section::AllRwys; seenAllRwys = true; }
			else
			{
				section = Section::Unknown;
				ignoreLine("unknown section (expected [SouthOps] or [AllRwys], case-sensitive)", line);
			}
			continue;
		}

		if (section == Section::None) { ignoreLine("entry before any section", line); continue; }
		if (section == Section::Unknown) continue; // already reported at the section header

		// length check first: never run the regex on arbitrarily long lines
		if (line.size() > maxEntryLen || !std::regex_match(line, validChars))
		{
			ignoreLine("invalid entry (only letters/digits, one entry per line)", line);
			continue;
		}

		// callsigns / aircraft types from EuroScope are upper case -> normalise so lower case entries still match
		// (regex above guarantees ASCII letters/digits only)
		std::ranges::transform(line, line.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });

		if (section == Section::SouthOps) this->southOps.insert(line);
		else this->acftAllRwys.insert(line);
	}

	if (ignored > maxReported)
		report(std::format("eddft3.conf: {} more ignored lines, see the eddft3 log.", ignored - maxReported));

	std::string problems;
	if (!seenSouthOps) problems += " Section [SouthOps] missing.";
	else if (this->southOps.empty()) problems += " Section [SouthOps] has no entries.";
	if (!seenAllRwys) problems += " Section [AllRwys] missing.";
	else if (this->acftAllRwys.empty()) problems += " Section [AllRwys] has no entries.";

	if (!problems.empty())
	{
		this->southOps.clear();
		this->acftAllRwys.clear();
		report("Config invalid (" + pathToDisplay(configPath) + "):" + problems + " Hints are disabled.");
		return;
	}

	this->configValid = true;
	report(std::format("Config loaded from {}: {} south operators, {} all-RWY aircraft types.",
		pathToDisplay(configPath), this->southOps.size(), this->acftAllRwys.size()));
}

void eddft3::eddft3Plugin::OnGetTagItem(EuroScopePlugIn::CFlightPlan FlightPlan, EuroScopePlugIn::CRadarTarget RadarTarget, int ItemCode, int TagData, char sItemString[16], int* pColorCode, COLORREF* pRGB, double* pFontSize)
{
	if (!FlightPlan.IsValid() || !RadarTarget.IsValid())
		return;

	if (ItemCode == eddft3::TAG_ITEM_DFT3_HINT)
	{
		if (!this->configValid) return; // no (complete) eddft3.conf -> show nothing rather than wrong hints

		*pColorCode = EuroScopePlugIn::TAG_COLOR_RGB_DEFINED;

		if (FlightPlan.GetFlightPlanData().GetDestination() == std::string("EDDF"))
		{
			std::string callsign(FlightPlan.GetCallsign());
			std::string acftType(FlightPlan.GetFlightPlanData().GetAircraftFPType());

			// check only operators landing in the south
			if (southOps.find(callsign.substr(0, 3)) != southOps.end() || acftAllRwys.find(acftType) == acftAllRwys.end())
			{
				std::string_view route = FlightPlan.GetFlightPlanData().GetRoute();

				size_t lastCharPos = route.find_last_not_of(' ');

				if (lastCharPos == std::string_view::npos)
				{
					eddft3::Logger::log("Route is empty or only contains spaces for flight " + callsign);
					return;
				}

				route.remove_suffix(route.size() - lastCharPos - 1);

				size_t lastSpacePos = route.find_last_of(' ');

				std::string_view lastRoutePart = (lastSpacePos == std::string_view::npos) ? route : route.substr(lastSpacePos + 1);

				if (!isSouthApp(std::string(lastRoutePart.begin(), lastRoutePart.end())))
				{	
					ackFpln.contains(callsign) ? *pRGB = RGB(colorWarn.r, colorWarn.g, colorWarn.b) : *pRGB = RGB(colorCaution.r, colorCaution.g, colorCaution.b);
					strcpy_s(sItemString, 16, "S");
				}
				else
				{
					*pRGB = RGB(colorOk.r, colorOk.g, colorOk.b);
					strcpy_s(sItemString, 16, "S");
				}
			}
		}
	}
}

void eddft3::eddft3Plugin::OnFunctionCall(int FunctionId, const char* sItemString, POINT Pt, RECT Area)
{
	if (FunctionId == eddft3::TAG_FUNC_DFT3_HINT_ACK)
	{
		EuroScopePlugIn::CFlightPlan aselFP = this->FlightPlanSelectASEL();
		if (!aselFP.IsValid())
		{
			eddft3::Logger::log("No valid flight plan selected for acknowledgment.");
			return;
		}
		
		eddft3::Logger::log("Acknowledging hint for flight: " + std::string(aselFP.GetCallsign()));
		this->ackFpln.emplace(aselFP.GetCallsign());
	}
}

bool eddft3::eddft3Plugin::OnCompileCommand(const char* sCommandLine)
{
	// only user-typed input reaches the regex / string handling here (std::regex_error, bad_alloc), so only this
	// callback is guarded - an exception escaping into EuroScope would close the whole program
	try
	{
		return this->handleCompileCommand(sCommandLine);
	}
	catch (const std::exception& e)
	{
		eddft3::Logger::log(std::string("Exception while handling command: ") + e.what());
		DisplayUserMessage("eddft3", "eddft3", (std::string("Command failed: ") + e.what()).c_str(), true, true, true, true, false);
	}
	catch (...)
	{
		eddft3::Logger::log("Unknown exception while handling command.");
		DisplayUserMessage("eddft3", "eddft3", "Command failed.", true, true, true, true, false);
	}
	return true;
}

bool eddft3::eddft3Plugin::handleCompileCommand(const char* sCommandLine)
{
	std::string command(sCommandLine);

	// only claim our own command (exact first token) - returning true stops EuroScope from passing the command to other plugins
	if (command == ".dft3" || command.starts_with(".dft3 "))
	{
		std::vector<std::string> parameters;
		auto commandSplit = command | std::ranges::views::split(' ');
		for (auto part : commandSplit)
		{
			if (std::string_view(part.begin(), part.end()) == std::string_view(".dft3")) continue;
			parameters.emplace_back(part.begin(), part.end());
		}

		if (std::find(parameters.begin(), parameters.end(), "log") != parameters.end())
		{
			if (!eddft3::Logger::isRunning())
				eddft3::Logger::initialize();
			else
				eddft3::Logger::shutdown();

			return true;
		}

		if(std::find(parameters.begin(), parameters.end(), "rgb") != parameters.end())
		{
			if(parameters.size() < 3)
			{
				DisplayUserMessage("eddft3", "eddft3", "Usage: .dft3 rgb (ok | warn | caution) RRR:GGG:BBB", true, true, true, true, false);
				eddft3::Logger::log("Insufficient parameters for RGB command. Command was: " + command);
				return true;
			}
			
			std::string rgbValue = parameters.back();
			std::string rgbMode = parameters[parameters.size() - 2];		

			static const std::regex rgbPattern(R"(^\s*\d{3}:\d{3}:\d{3}\s*$)");

			if (rgbMode != "ok" && rgbMode != "warn" && rgbMode != "caution")
			{
				DisplayUserMessage("eddft3", "eddft3", ("Invalid RGB mode '" + rgbMode + "'. Expected ok, warn or caution.").c_str(), true, true, true, true, false);
				eddft3::Logger::log("Invalid RGB mode. Expected 'ok', 'warn', or 'caution'. Current value: " + rgbMode);
				return true;
			}

			if (!std::regex_match(rgbValue, rgbPattern))
			{
				DisplayUserMessage("eddft3", "eddft3", ("Invalid RGB value '" + rgbValue + "'. Expected RRR:GGG:BBB (e.g. 255:000:000 for red).").c_str(), true, true, true, true, false);
				eddft3::Logger::log("Invalid RGB command format. Expected format: .dft3 rgb R:G:B (e.g. .dft3 rgb 255:000:000 for red). Current value: " + rgbValue);
				return true;
			}

			auto colorParts = rgbValue | std::ranges::views::split(':');

			int idx = 0;
			color tmpColor{ 0, 0, 0 };
			bool outOfRange = false;

			for (auto part : colorParts)
			{
				int value = 0;
				auto first = &*part.begin();
				auto last = first + std::ranges::distance(part);

				auto [_, ec] = std::from_chars(first, last, value);

				if (ec == std::errc{} && value >= 0 && value <= 255)
				{
					if (idx == 0) tmpColor.r = (uint8_t)value;
					if (idx == 1) tmpColor.g = (uint8_t)value;
					if (idx == 2) tmpColor.b = (uint8_t)value;
				}
				else outOfRange = true;

				idx++;
			}

			if (outOfRange)
			{
				DisplayUserMessage("eddft3", "eddft3", ("Invalid RGB value '" + rgbValue + "'. Each channel must be between 000 and 255.").c_str(), true, true, true, true, false);
				eddft3::Logger::log("RGB channel out of range (0-255). Current value: " + rgbValue);
				return true;
			}

			std::string formattedColor = std::format("{:03}.{:03}.{:03}", tmpColor.r, tmpColor.g, tmpColor.b);

			// premature saving of settings - will be prompted on ES closure
			if (rgbMode == "ok")
			{
				colorOk = tmpColor;
				eddft3::Logger::log("Setting OK color to: " + formattedColor);
				this->SaveDataToSettings("okColor", "south RWY ok color", formattedColor.c_str());
			}
			else if (rgbMode == "warn")
			{
				colorWarn = tmpColor;
				eddft3::Logger::log("Setting WARN color to: " + formattedColor);
				this->SaveDataToSettings("warnColor", "south RWY warning color", formattedColor.c_str());
			}
			else if (rgbMode == "caution")
			{
				colorCaution = tmpColor;
				eddft3::Logger::log("Setting CAUTION color to: " + formattedColor);
				this->SaveDataToSettings("cautionColor", "south RWY caution color", formattedColor.c_str());
			}

			DisplayUserMessage("eddft3", "eddft3", (rgbMode + " color set to " + formattedColor).c_str(), true, true, true, true, false);

			return true;
		}
		
		if (std::find(parameters.begin(), parameters.end(), "reset") != parameters.end())
		{
			this->activeAppAtc.clear();
			DisplayUserMessage("eddft3", "eddft3", "Active app ATC list cleared via command.", true, true, true, true, false);
			eddft3::Logger::log("Active app ATC list cleared via command.");
			this->ackFpln.clear();
			DisplayUserMessage("eddft3", "eddft3", "Acknowledged flight plans cleared via command.", true, true, true, true, false);
			eddft3::Logger::log("Acknowledged flight plans cleared via command.");

			return true;
		}

		if (std::find(parameters.begin(), parameters.end(), "lists") != parameters.end())
		{
			std::string list;

			DisplayUserMessage("eddft3", "eddft3", "Displaying lists...", true, true, true, true, false);

			for (const auto& el : this->southOps)
			{
				if (!list.empty()) list += ", ";
				list += el;
			}
			DisplayUserMessage("eddft3", "eddft3", ("South Ops List (" + std::to_string(this->southOps.size()) + "): " + list).c_str(), true, true, true, true, false);

			list.clear();
			for (const auto& el : this->acftAllRwys)
			{
				if (!list.empty()) list += ", ";
				list += el;
			}
			DisplayUserMessage("eddft3", "eddft3", ("All RWY List (" + std::to_string(this->acftAllRwys.size()) + "): " + list).c_str(), true, true, true, true, false);

			return true;
		}

		DisplayUserMessage("eddft3", "eddft3", ("Unknown command: " + command).c_str(), true, true, true, true, false);
		eddft3::Logger::log("Unknown command parameter. Command was: " + command);
		return true;
	}

	return false;
}

void eddft3::eddft3Plugin::OnControllerPositionUpdate(EuroScopePlugIn::CController Controller)
{
	if (!Controller.IsValid() || !Controller.IsController()) return;
	if (Controller.GetPrimaryFrequency() == 199.998 || Controller.GetCallsign() == ControllerMyself().GetCallsign()) return;

	std::string_view callsign(Controller.GetCallsign());

	if (callsign.starts_with("EDDF") && callsign.ends_with("APP")) this->activeAppAtc.emplace(callsign);
}

eddft3::eddft3Plugin* pEddft3Plugin = nullptr;

// Diese Funktion wird von EuroScope aufgerufen, wenn das Plugin geladen wird
void __declspec(dllexport) EuroScopePlugInInit(EuroScopePlugIn::CPlugIn** ppPlugInInstance)
{
	// eddft3::Logger::initialize(); // - disabled 
	*ppPlugInInstance = pEddft3Plugin = new eddft3::eddft3Plugin();
}

// Diese Funktion wird beim Entladen aufgerufen
void __declspec(dllexport) EuroScopePlugInExit(void)
{
	eddft3::Logger::log("eddft3 shutdown...");
	if (pEddft3Plugin != nullptr)
	{
		delete pEddft3Plugin;
		pEddft3Plugin = nullptr;
	}
	eddft3::Logger::shutdown();
}