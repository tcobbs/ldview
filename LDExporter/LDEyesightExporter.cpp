#include "LDEyesightExporter.h"
#include <TCFoundation/mystring.h>
#include <TCFoundation/TCLocalStrings.h>
#include <TCFoundation/TCMacros.h>
#include <TCFoundation/TCProgressAlert.h>
#include <TCFoundation/TCUserDefaults.h>
#include <LDLoader/LDLMainModel.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef WIN32
#include <windows.h>
#include <shellapi.h>
#else // WIN32
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif // !WIN32

#if defined WIN32 && defined(_MSC_VER) && _MSC_VER >= 1400 && defined(_DEBUG)
#define new DEBUG_CLIENTBLOCK
#endif

// The values of the Environment setting, in the order of its options.
static const char *const s_environments[] =
{
	"outdoor",
	"lightbox",
	"night",
	"night-courtyard",
	"night-street",
	"space",
	NULL, // Plain: --ldraw-scene plain
};
static const long s_environmentCount =
	(long)(sizeof(s_environments) / sizeof(s_environments[0]));

// The values of the Device setting; the first passes no --device.
static const char *const s_devices[] =
{
	NULL,
	"CPU",
	"CUDA",
	"HIP",
	"ONEAPI",
	"METAL",
};
static const long s_deviceCount =
	(long)(sizeof(s_devices) / sizeof(s_devices[0]));

// Values are saved and double as option indices: add new ones at the end.
enum
{
	BackgroundEnvironment,
	BackgroundColor,
	BackgroundTransparent,
	BackgroundWhite,
};

static bool isFile(const std::string &path)
{
	TCStat statData;

	return !path.empty() && ucstat(path.c_str(), &statData) == 0 &&
		(statData.st_mode & S_IFDIR) == 0;
}

#ifdef WIN32
// The value of an environment variable as UTF-8; empty if it isn't set.
static std::string environmentVariable(CUCSTR name)
{
	DWORD size = GetEnvironmentVariableUC(name, NULL, 0);
	std::string result;

	if (size > 0)
	{
		ucstring value;

		value.resize(size);
		DWORD length = GetEnvironmentVariableUC(name, &value[0], size);
		if (length < size)
		{
			value.resize(length);
			ucstringtoutf8(result, value);
		}
	}
	return result;
}
#else // WIN32
// The value of an environment variable; empty if it isn't set.
static std::string environmentVariable(const char *name)
{
	const char *value = getenv(name);

	return value != NULL ? value : "";
}
#endif // !WIN32

// The path with ".." and doubled separators resolved by cleanedUpPath().
// Windows network paths (\\server\share) are kept as they are, because
// cleanedUpPath() would merge their leading backslashes.
static std::string cleanPath(const std::string &path)
{
#ifdef WIN32
	if (path.size() >= 2 && (path[0] == '\\' || path[0] == '/') &&
		(path[1] == '\\' || path[1] == '/'))
	{
		return path;
	}
#endif // WIN32
	char *cleaned = cleanedUpPath(path.c_str());
	std::string result = cleaned;

	delete[] cleaned;
	return result;
}

// Splits text at white space; double quotes group words.
static void splitArguments(
	const std::string &text,
	std::vector<std::string> &arguments)
{
	std::string current;
	bool inQuotes = false;
	bool haveArgument = false;

	for (size_t i = 0; i < text.size(); i++)
	{
		char c = text[i];

		if (c == '"')
		{
			inQuotes = !inQuotes;
			haveArgument = true;
		}
		else if (!inQuotes && (c == ' ' || c == '\t' || c == '\r' ||
			c == '\n'))
		{
			if (haveArgument)
			{
				arguments.push_back(current);
				current.clear();
				haveArgument = false;
			}
		}
		else
		{
			current += c;
			haveArgument = true;
		}
	}
	if (haveArgument)
	{
		arguments.push_back(current);
	}
}

static std::string numberString(double value)
{
	if (fabs(value) < 1e-9)
	{
		value = 0.0;
	}
	return ftostr(value, 6, true);
}

LDEyesightExporter::LDEyesightExporter(void)
	: LDExporter("EyesightExporter/"),
	m_windowClosed(false)
{
	loadSettings();
}

LDEyesightExporter::~LDEyesightExporter(void)
{
}

void LDEyesightExporter::dealloc(void)
{
	LDExporter::dealloc();
}

ucstring LDEyesightExporter::getTypeDescription(void) const
{
	return ls(_UC("EyesightTypeDescription"));
}

void LDEyesightExporter::loadSettings(void)
{
	LDExporter::loadSettings();
	m_executable = pathForKey("Executable", "");
	m_imageWidth = longForKey("ImageWidth", 1280);
	m_imageHeight = longForKey("ImageHeight", 0);
	m_samples = longForKey("Samples", 256);
	m_environment = longForKey("Environment", 0);
	m_background = longForKey("Background", BackgroundWhite);
	m_groundShadow = boolForKey("GroundShadow", true);
	m_studLogo = longForKey("StudLogo", 4);
	m_environmentBrightness = longForKey("EnvironmentBrightness", 100);
	m_modelLights = longForKey("ModelLights", 100);
	m_lightBeams = longForKey("LightBeams", 0);
	m_device = longForKey("Device", 0);
	char *extraArguments = stringForKey("ExtraArguments", "");
	m_extraArguments = extraArguments != NULL ? extraArguments : "";
	delete[] extraArguments;
	m_openImage = boolForKey("OpenImage", true);
	m_renderInBackground = boolForKey("RenderInBackground", false);
	if (m_environment < 0 || m_environment >= s_environmentCount)
	{
		m_environment = 0;
	}
	if (m_background < BackgroundEnvironment ||
		m_background > BackgroundWhite)
	{
		m_background = BackgroundWhite;
	}
	if (m_environmentBrightness < 0)
	{
		m_environmentBrightness = 0;
	}
	if (m_modelLights < 0)
	{
		m_modelLights = 0;
	}
	if (m_lightBeams < 0 || m_lightBeams > 50)
	{
		m_lightBeams = m_lightBeams < 0 ? 0 : 50;
	}
	if (m_device < 0 || m_device >= s_deviceCount)
	{
		m_device = 0;
	}
}

void LDEyesightExporter::initSettings(void) const
{
	ucstring executable;

	utf8toucstring(executable, m_executable);
	LDExporterSetting *pGroup = addSettingGroup(ls(_UC("EyesightRenderer")));
	if (pGroup == NULL)
	{
		return;
	}
	addSetting(pGroup, LDExporterSetting(ls(_UC("EyesightExecutable")),
		executable.c_str(), udKey("Executable").c_str(), true));
	m_settings.back().setTooltip("EyesightExecutableTT");
	if (addSetting(pGroup, LDExporterSetting(ls(_UC("EyesightDevice")),
		udKey("Device").c_str())))
	{
		LDExporterSetting &setting = m_settings.back();

		setting.addOption(0, ls(_UC("EyesightDeviceDefault")));
		for (long i = 1; i < s_deviceCount; i++)
		{
			ucstring name;

			utf8toucstring(name, s_devices[i]);
			setting.addOption(i, name);
		}
		setting.selectOption(m_device);
		setting.setTooltip("EyesightDeviceTT");
	}
	addSetting(pGroup, LDExporterSetting(ls(_UC("EyesightRenderInBackground")),
		m_renderInBackground, udKey("RenderInBackground").c_str()));
	m_settings.back().setTooltip("EyesightRenderInBackgroundTT");
	addSetting(pGroup, LDExporterSetting(ls(_UC("EyesightExtraArguments")),
		ucstring().c_str(), udKey("ExtraArguments").c_str()));
	{
		ucstring extra;

		utf8toucstring(extra, m_extraArguments);
		m_settings.back().setValue(extra.c_str());
		m_settings.back().setTooltip("EyesightExtraArgumentsTT");
	}

	pGroup = addSettingGroup(ls(_UC("EyesightImage")));
	if (pGroup == NULL)
	{
		return;
	}
	addSetting(pGroup, ls(_UC("EyesightImageWidth")), m_imageWidth,
		udKey("ImageWidth").c_str(), 16L, 16384L);
	addSetting(pGroup, ls(_UC("EyesightImageHeight")), m_imageHeight,
		udKey("ImageHeight").c_str(), 0L, 16384L);
	m_settings.back().setTooltip("EyesightImageHeightTT");
	addSetting(pGroup, ls(_UC("EyesightSamples")), m_samples,
		udKey("Samples").c_str(), 1L, 100000L);
	m_settings.back().setTooltip("EyesightSamplesTT");
	addSetting(pGroup, LDExporterSetting(ls(_UC("EyesightOpenImage")),
		m_openImage, udKey("OpenImage").c_str()));

	pGroup = addSettingGroup(ls(_UC("EyesightScene")));
	if (pGroup == NULL)
	{
		return;
	}
	if (addSetting(pGroup, LDExporterSetting(ls(_UC("EyesightEnvironment")),
		udKey("Environment").c_str())))
	{
		LDExporterSetting &setting = m_settings.back();

		setting.addOption(0, ls(_UC("EyesightEnvOutdoor")));
		setting.addOption(1, ls(_UC("EyesightEnvLightbox")));
		setting.addOption(2, ls(_UC("EyesightEnvNight")));
		setting.addOption(3, ls(_UC("EyesightEnvNightCourtyard")));
		setting.addOption(4, ls(_UC("EyesightEnvNightStreet")));
		setting.addOption(5, ls(_UC("EyesightEnvSpace")));
		setting.addOption(6, ls(_UC("EyesightEnvPlain")));
		setting.selectOption(m_environment);
		setting.setTooltip("EyesightEnvironmentTT");
	}
	if (addSetting(pGroup, LDExporterSetting(ls(_UC("EyesightBackground")),
		udKey("Background").c_str())))
	{
		LDExporterSetting &setting = m_settings.back();

		setting.addOption(BackgroundEnvironment,
			ls(_UC("EyesightBackgroundEnvironment")));
		setting.addOption(BackgroundColor,
			ls(_UC("EyesightBackgroundColor")));
		setting.addOption(BackgroundTransparent,
			ls(_UC("EyesightBackgroundTransparent")));
		setting.addOption(BackgroundWhite,
			ls(_UC("EyesightBackgroundWhite")));
		setting.selectOption(m_background);
	}
	addSetting(pGroup, ls(_UC("EyesightEnvironmentBrightness")),
		m_environmentBrightness, udKey("EnvironmentBrightness").c_str(), 0L,
		1000L);
	m_settings.back().setTooltip("EyesightEnvironmentBrightnessTT");
	addSetting(pGroup, ls(_UC("EyesightModelLights")), m_modelLights,
		udKey("ModelLights").c_str(), 0L, 1000L);
	m_settings.back().setTooltip("EyesightModelLightsTT");
	addSetting(pGroup, ls(_UC("EyesightLightBeams")), m_lightBeams,
		udKey("LightBeams").c_str(), 0L, 50L);
	m_settings.back().setTooltip("EyesightLightBeamsTT");
	addSetting(pGroup, LDExporterSetting(ls(_UC("EyesightGroundShadow")),
		m_groundShadow, udKey("GroundShadow").c_str()));
	addSetting(pGroup, ls(_UC("EyesightStudLogo")), m_studLogo,
		udKey("StudLogo").c_str(), 0L, 5L);
	m_settings.back().setTooltip("EyesightStudLogoTT");
}

void LDEyesightExporter::getImageSize(long &width, long &height) const
{
	width = m_imageWidth > 0 ? m_imageWidth : 1280;
	height = m_imageHeight;
	if (height <= 0)
	{
		// Keep the aspect ratio of the 3D view.
		if (m_width > 0 && m_height > 0)
		{
			height = (long)(width * (double)m_height / (double)m_width + 0.5);
		}
		else
		{
			height = width * 3 / 4;
		}
		if (height < 1)
		{
			height = 1;
		}
	}
}

std::string LDEyesightExporter::getCameraOption(
	long imageWidth,
	long imageHeight) const
{
	double location[3];
	double lookAt[3];
	double up[3];
	// LDView's field of view applies to the smaller side of the view (see
	// LDExporter::getHFov). eyesight-ng takes the vertical one.
	double fov = m_fov;

	getCameraVectors(location, lookAt, up);
	if (imageWidth < imageHeight)
	{
		fov = 2.0 * rad2deg(atan(tan(deg2rad(m_fov / 2.0)) *
			(double)imageHeight / (double)imageWidth));
	}
	std::string text = "POSITION";

	for (int i = 0; i < 3; i++)
	{
		text += " " + numberString(location[i]);
	}
	text += " TARGET";
	for (int i = 0; i < 3; i++)
	{
		text += " " + numberString(lookAt[i]);
	}
	text += " UP";
	for (int i = 0; i < 3; i++)
	{
		text += " " + numberString(up[i]);
	}
	text += " FOV " + numberString(fov);
	text += " NAME LDView";
	return text;
}

// The configured executable, else eyesight-ng found in the PATH, in ~/bin
// (not on Windows) or in its usual install folders.
std::string LDEyesightExporter::findExecutable(void) const
{
	if (!m_executable.empty())
	{
		return m_executable;
	}
	std::vector<std::string> names;
	std::vector<std::string> pathFolders;
	std::vector<std::string> folders;
	// eyesight-ng is the program's name. The executable in every package is
	// called eyesight (a drop-in name for the renderer it replaces): the
	// Windows package ships only eyesight.exe, while the Linux deb/rpm
	// packages and the Homebrew formula also install an eyesight-ng command
	// next to an eyesight command. So eyesight-ng is tried first, and
	// eyesight is the fallback.
#ifdef WIN32
	const char separator[] = ";";
	const char slash = '\\';

	names.push_back("eyesight-ng.exe");
	names.push_back("eyesight.exe");
	componentsSeparatedByString(pathFolders, environmentVariable(_UC("PATH")),
		separator);
#else // WIN32
	const char separator[] = ":";
	const char slash = '/';

	names.push_back("eyesight-ng");
	names.push_back("eyesight");
	componentsSeparatedByString(pathFolders, environmentVariable("PATH"),
		separator);
#endif // !WIN32
	for (size_t i = 0; i < pathFolders.size(); i++)
	{
		if (!pathFolders[i].empty())
		{
			folders.push_back(pathFolders[i]);
		}
	}
#ifdef WIN32
	std::string programFiles = environmentVariable(_UC("ProgramFiles"));

	if (!programFiles.empty())
	{
		folders.push_back(programFiles + "\\eyesight-ng");
	}
#else // WIN32
	std::string home = environmentVariable("HOME");

	if (!home.empty())
	{
		folders.push_back(home + "/bin");
	}
#ifdef __APPLE__
	// Apps started from the Finder don't get the shell's PATH.
	folders.push_back("/opt/homebrew/bin");
	folders.push_back("/usr/local/bin");
#else // __APPLE__
	folders.push_back("/usr/bin");
	folders.push_back("/opt/eyesight-ng");
#endif // !__APPLE__
#endif // !WIN32
	for (size_t i = 0; i < folders.size(); i++)
	{
		std::string folder = folders[i];

		if (folder[folder.size() - 1] != slash)
		{
			folder += slash;
		}
		for (size_t j = 0; j < names.size(); j++)
		{
			std::string candidate = cleanPath(folder + names[j]);

			if (isFile(candidate))
			{
				return candidate;
			}
		}
	}
	return "";
}

bool LDEyesightExporter::buildArguments(
	LDLModel *pTopModel,
	std::vector<std::string> &arguments)
{
	std::string executable = findExecutable();
	long width, height;

	if (executable.empty())
	{
		m_errorMessage = ls(_UC("EyesightNotFound"));
		return false;
	}
	if (!pTopModel->isMainModel())
	{
		// eyesight-ng reads the model file itself and renders its main model.
		m_errorMessage = ls(_UC("EyesightMainModelOnly"));
		return false;
	}
	getImageSize(width, height);
	arguments.push_back(executable);
	if (m_renderInBackground)
	{
		// No eyesight-ng window; "Sample N/M" lines show the progress.
		arguments.push_back("--background");
		arguments.push_back("--sample-progress");
	}
	else
	{
		// eyesight-ng shows the render live in its own window, which closes
		// when the image is saved. It prints no sample progress then.
		arguments.push_back("--autoexit");
	}
	arguments.push_back("--ldrawfile");
	arguments.push_back(pTopModel->getFilename());
	if (LDLModel::lDrawDir() != NULL && LDLModel::lDrawDir()[0])
	{
		arguments.push_back("--ldraw-dir");
		arguments.push_back(LDLModel::lDrawDir());
	}
	arguments.push_back("--output");
	arguments.push_back(m_filename);
	arguments.push_back("--width");
	arguments.push_back(ltostr(width));
	arguments.push_back("--height");
	arguments.push_back(ltostr(height));
	arguments.push_back("--samples");
	arguments.push_back(ltostr(m_samples > 0 ? m_samples : 256));
	arguments.push_back("--ldraw-camera");
	arguments.push_back(getCameraOption(width, height));
	if (s_environments[m_environment] != NULL)
	{
		arguments.push_back("--ldraw-environment");
		arguments.push_back(s_environments[m_environment]);
	}
	else
	{
		arguments.push_back("--ldraw-scene");
		arguments.push_back("plain");
	}
	if (s_environments[m_environment] != NULL && m_environmentBrightness != 100)
	{
		// The environment's light and background; not the model's own lights.
		arguments.push_back("--env-intensity");
		arguments.push_back(numberString(m_environmentBrightness / 100.0));
	}
	if (m_modelLights != 100)
	{
		// Lights placed in the model (!LEOCAD LIGHT lines, for example from LeoCAD).
		arguments.push_back("--ldraw-light-intensity");
		arguments.push_back(numberString(m_modelLights / 100.0));
	}
	if (m_lightBeams > 0)
	{
		// Visible beams need eyesight-ng's physical light model, in which the
		// model's lights also shine through transparent parts and light the
		// ground.
		arguments.push_back("--legacy");
		arguments.push_back("false");
		arguments.push_back("--ldraw-haze");
		arguments.push_back(numberString(m_lightBeams / 100.0));
	}
	if (m_background == BackgroundTransparent)
	{
		arguments.push_back("--transparent");
	}
	else if (m_background == BackgroundWhite)
	{
		arguments.push_back("--ldraw-background-color");
		arguments.push_back("FFFFFF");
	}
	else if (m_background == BackgroundColor)
	{
		char color[16];

		snprintf(color, sizeof(color), "%02X%02X%02X",
			(int)(m_backgroundR * 255.0f + 0.5f),
			(int)(m_backgroundG * 255.0f + 0.5f),
			(int)(m_backgroundB * 255.0f + 0.5f));
		arguments.push_back("--ldraw-background-color");
		arguments.push_back(color);
	}
	if (!m_groundShadow)
	{
		arguments.push_back("--ldraw-ground");
		arguments.push_back("none");
	}
	arguments.push_back("--ldraw-stud-logo");
	arguments.push_back(ltostr(m_studLogo));
	if (s_devices[m_device] != NULL)
	{
		arguments.push_back("--device");
		arguments.push_back(s_devices[m_device]);
	}
	splitArguments(m_extraArguments, arguments);
	return true;
}

// Reads the renderer's output: "Sample N/M" lines (--sample-progress) move the
// progress bar; the last other lines are kept for an error message.
void LDEyesightExporter::handleOutput(
	std::string &pending,
	const char *data,
	size_t size,
	std::string &lastLines,
	bool *aborted)
{
	pending.append(data, size);
	size_t lineEnd;

	while ((lineEnd = pending.find_first_of("\r\n")) != std::string::npos)
	{
		std::string line = pending.substr(0, lineEnd);
		int sample, samples;

		pending.erase(0, lineEnd + 1);
		if (line.empty())
		{
			continue;
		}
		if (sscanf(line.c_str(), "Sample %d/%d", &sample, &samples) == 2 &&
			samples > 0)
		{
			float progress = (float)sample / (float)samples;

			// Keep below 1.0 until the renderer has written the image.
			if (progress > 0.99f)
			{
				progress = 0.99f;
			}
			TCProgressAlert::send("LDEyesightExporter",
				ls(_UC("EyesightRendering")), progress, aborted, this);
		}
		else
		{
			// The user closed eyesight-ng's window: a cancel, not an error,
			// although eyesight-ng then exits with 1.
			if (line.find("Viewer window closed while rendering") !=
				std::string::npos)
			{
				m_windowClosed = true;
			}
			lastLines += line;
			lastLines += "\n";
			if (lastLines.size() > 2000)
			{
				lastLines.erase(0, lastLines.size() - 2000);
			}
		}
	}
}

#ifdef WIN32

// One argument for CreateProcess's command line (the rules of
// CommandLineToArgvW).
static void appendQuotedArgument(std::wstring &commandLine,
	const std::wstring &argument)
{
	if (!commandLine.empty())
	{
		commandLine += L' ';
	}
	if (!argument.empty() &&
		argument.find_first_of(L" \t\n\v\"") == std::wstring::npos)
	{
		commandLine += argument;
		return;
	}
	commandLine += L'"';
	for (size_t i = 0; ; i++)
	{
		size_t backslashes = 0;

		while (i < argument.size() && argument[i] == L'\\')
		{
			i++;
			backslashes++;
		}
		if (i == argument.size())
		{
			commandLine.append(backslashes * 2, L'\\');
			break;
		}
		else if (argument[i] == L'"')
		{
			commandLine.append(backslashes * 2 + 1, L'\\');
			commandLine += L'"';
		}
		else
		{
			commandLine.append(backslashes, L'\\');
			commandLine += argument[i];
		}
	}
	commandLine += L'"';
}

int LDEyesightExporter::runRenderer(const std::vector<std::string> &arguments)
{
	std::wstring commandLine;
	std::wstring executable;
	SECURITY_ATTRIBUTES securityAttributes;
	HANDLE readPipe = NULL;
	HANDLE writePipe = NULL;
	STARTUPINFOW startupInfo;
	PROCESS_INFORMATION processInfo;
	std::string pending;
	std::string lastLines;
	bool aborted = false;
	DWORD exitCode = 1;

	utf8towstring(executable, arguments[0]);
	for (size_t i = 0; i < arguments.size(); i++)
	{
		std::wstring argument;

		utf8towstring(argument, arguments[i]);
		// On Windows, utf8towstring() keeps the terminating NUL in the string.
		while (!argument.empty() && argument[argument.size() - 1] == L'\0')
		{
			argument.resize(argument.size() - 1);
		}
		appendQuotedArgument(commandLine, argument);
	}
	memset(&securityAttributes, 0, sizeof(securityAttributes));
	securityAttributes.nLength = sizeof(securityAttributes);
	securityAttributes.bInheritHandle = TRUE;
	if (!CreatePipe(&readPipe, &writePipe, &securityAttributes, 0))
	{
		m_errorMessage = ls(_UC("EyesightStartFailed"));
		return 1;
	}
	SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
	memset(&startupInfo, 0, sizeof(startupInfo));
	startupInfo.cb = sizeof(startupInfo);
	startupInfo.dwFlags = STARTF_USESTDHANDLES;
	startupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
	startupInfo.hStdOutput = writePipe;
	startupInfo.hStdError = writePipe;
	memset(&processInfo, 0, sizeof(processInfo));
	std::vector<wchar_t> commandLineBuffer(commandLine.begin(),
		commandLine.end());
	commandLineBuffer.push_back(0);
	if (!CreateProcessW(executable.c_str(), &commandLineBuffer[0], NULL, NULL,
		TRUE, CREATE_NO_WINDOW, NULL, NULL, &startupInfo, &processInfo))
	{
		CloseHandle(readPipe);
		CloseHandle(writePipe);
		m_errorMessage = ls(_UC("EyesightStartFailed"));
		return 1;
	}
	CloseHandle(writePipe);
	TCProgressAlert::send("LDEyesightExporter", ls(_UC("EyesightRendering")),
		0.0f, &aborted, this);
	for (;;)
	{
		DWORD available = 0;
		char buffer[4096];

		if (aborted)
		{
			TerminateProcess(processInfo.hProcess, 1);
			break;
		}
		if (PeekNamedPipe(readPipe, NULL, 0, NULL, &available, NULL) &&
			available > 0)
		{
			DWORD count = 0;

			if (ReadFile(readPipe, buffer, sizeof(buffer), &count, NULL) &&
				count > 0)
			{
				handleOutput(pending, buffer, count, lastLines, &aborted);
			}
			continue;
		}
		if (WaitForSingleObject(processInfo.hProcess, 100) == WAIT_OBJECT_0)
		{
			// Read what is left in the pipe.
			DWORD count = 0;

			while (ReadFile(readPipe, buffer, sizeof(buffer), &count, NULL) &&
				count > 0)
			{
				handleOutput(pending, buffer, count, lastLines, &aborted);
			}
			break;
		}
		// Keeps the user interface responsive and lets the user cancel.
		TCProgressAlert::send("LDEyesightExporter", "", -1.0f, &aborted,
			this);
	}
	WaitForSingleObject(processInfo.hProcess, INFINITE);
	GetExitCodeProcess(processInfo.hProcess, &exitCode);
	CloseHandle(processInfo.hProcess);
	CloseHandle(processInfo.hThread);
	CloseHandle(readPipe);
	if (aborted || m_windowClosed)
	{
		return 1;
	}
	if (exitCode != 0)
	{
		ucstring details;

		utf8toucstring(details, lastLines);
		m_errorMessage = ls(_UC("EyesightRenderFailed"));
		m_errorMessage += details;
		return 1;
	}
	return 0;
}

void LDEyesightExporter::openImage(void) const
{
	std::wstring filename;

	utf8towstring(filename, m_filename);
	ShellExecuteW(NULL, L"open", filename.c_str(), NULL, NULL, SW_SHOWNORMAL);
}

#else // WIN32

int LDEyesightExporter::runRenderer(const std::vector<std::string> &arguments)
{
	// posix_spawnp() takes non-const strings, so pass a modifiable copy.
	std::vector<std::string> args = arguments;
	std::vector<char *> argv;
	int fds[2];
	posix_spawn_file_actions_t actions;
	pid_t pid = 0;
	std::string pending;
	std::string lastLines;
	bool aborted = false;
	int status = 0;

	for (size_t i = 0; i < arguments.size(); i++)
	{
		argv.push_back(&args[i][0]);
	}
	argv.push_back(NULL);
	if (pipe(fds) != 0)
	{
		m_errorMessage = ls(_UC("EyesightStartFailed"));
		return 1;
	}
	fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_addclose(&actions, fds[0]);
	posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
	posix_spawn_file_actions_adddup2(&actions, fds[1], STDERR_FILENO);
	posix_spawn_file_actions_addclose(&actions, fds[1]);
	int spawnResult = posix_spawnp(&pid, argv[0], &actions, NULL, &argv[0],
		environ);
	posix_spawn_file_actions_destroy(&actions);
	close(fds[1]);
	if (spawnResult != 0)
	{
		close(fds[0]);
		m_errorMessage = ls(_UC("EyesightStartFailed"));
		return 1;
	}
	TCProgressAlert::send("LDEyesightExporter", ls(_UC("EyesightRendering")),
		0.0f, &aborted, this);
	for (;;)
	{
		struct pollfd pollData;
		char buffer[4096];

		if (aborted)
		{
			kill(pid, SIGTERM);
			break;
		}
		pollData.fd = fds[0];
		pollData.events = POLLIN;
		pollData.revents = 0;
		int ready = poll(&pollData, 1, 100);

		if (ready < 0 && errno != EINTR)
		{
			break;
		}
		if (ready > 0)
		{
			ssize_t count = read(fds[0], buffer, sizeof(buffer));

			if (count > 0)
			{
				handleOutput(pending, buffer, (size_t)count, lastLines,
					&aborted);
				continue;
			}
			if (count == 0 || (count < 0 && errno != EINTR &&
				errno != EAGAIN))
			{
				// End of output: the renderer has exited or is exiting.
				break;
			}
		}
		// Keeps the user interface responsive and lets the user cancel.
		TCProgressAlert::send("LDEyesightExporter", "", -1.0f, &aborted,
			this);
	}
	close(fds[0]);
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
	{
	}
	if (aborted || m_windowClosed)
	{
		return 1;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
	{
		ucstring details;

		utf8toucstring(details, lastLines);
		m_errorMessage = ls(_UC("EyesightRenderFailed"));
		m_errorMessage += details;
		return 1;
	}
	return 0;
}

void LDEyesightExporter::openImage(void) const
{
#ifdef __APPLE__
	const char *opener = "/usr/bin/open";
#else // __APPLE__
	const char *opener = "xdg-open";
#endif // !__APPLE__
	char *argv[3];
	pid_t pid = 0;
	posix_spawn_file_actions_t actions;

	argv[0] = const_cast<char *>(opener);
	argv[1] = const_cast<char *>(m_filename.c_str());
	argv[2] = NULL;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null",
		O_WRONLY, 0);
	posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null",
		O_WRONLY, 0);
	if (posix_spawnp(&pid, opener, &actions, NULL, argv, environ) == 0)
	{
		// xdg-open and open return quickly; don't leave a zombie.
		int status;

		waitpid(pid, &status, 0);
	}
	posix_spawn_file_actions_destroy(&actions);
}

#endif // !WIN32

int LDEyesightExporter::doExport(LDLModel *pTopModel)
{
	std::vector<std::string> arguments;

	loadSettings();
	m_errorMessage.clear();
	m_windowClosed = false;
	if (pTopModel == NULL || !buildArguments(pTopModel, arguments))
	{
		return 1;
	}
	int result = runRenderer(arguments);

	// 2.0 ends the progress display, as at the end of loading a model.
	TCProgressAlert::send("LDEyesightExporter", ls(_UC("EyesightDone")),
		2.0f, this);
	if (result == 0 && m_openImage)
	{
		openImage();
	}
	return result;
}
