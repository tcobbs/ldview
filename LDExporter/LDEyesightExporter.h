#ifndef __LDEYESIGHTEXPORTER_H__
#define __LDEYESIGHTEXPORTER_H__

#include "LDExporter.h"

// Renders the current view with eyesight-ng, a Cycles-based renderer that runs as a
// separate program (https://gitlab.com/eyesight-ng/eyesight-ng). Nothing of eyesight-ng
// is linked into LDView: the exporter starts the renderer with the model file, the
// LDraw folder and the camera of the current view on its command line, shows the
// render progress, and writes the image to the export filename.
class LDEyesightExporter : public LDExporter
{
public:
	LDEyesightExporter(void);
	virtual int doExport(LDLModel *pTopModel);
	virtual std::string getExtension(void) const { return "png"; }
	virtual ucstring getTypeDescription(void) const;

	// The camera of the current view as the text of eyesight-ng's --ldraw-camera
	// option (LDraw coordinates, vertical field of view for the given image size).
	std::string getCameraOption(long imageWidth, long imageHeight) const;
protected:
	~LDEyesightExporter(void);
	void dealloc(void);
	virtual void initSettings(void) const;
	// NOTE: loadSettings is NOT virtual: it's called from the constructor.
	void loadSettings(void);
	std::string findExecutable(void) const;
	void getImageSize(long &width, long &height) const;
	bool buildArguments(LDLModel *pTopModel,
		std::vector<std::string> &arguments);
	int runRenderer(const std::vector<std::string> &arguments);
	void handleOutput(std::string &pending, const char *data, size_t size,
		std::string &lastLines, bool *aborted);
	void openImage(void) const;

	std::string m_executable;
	long m_imageWidth;
	long m_imageHeight;
	long m_samples;
	long m_environment;
	long m_background;
	bool m_groundShadow;
	long m_studLogo;
	long m_environmentBrightness;
	long m_modelLights;
	long m_lightBeams;
	long m_device;
	std::string m_extraArguments;
	bool m_openImage;
	bool m_renderInBackground;
	bool m_windowClosed;
};

#endif // __LDEYESIGHTEXPORTER_H__
