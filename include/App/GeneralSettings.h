#pragma once

#include <QString>

// General application settings the document window reads at start-up: undo depth, navigation-tree font size, default
// skybox presets, and the navigation panel's pinned state. One typed getter per value with its default; the Settings
// dialog is still the writer of the first four. Key strings are unchanged.
namespace GeneralSettings
{
	int undoLimit();                            // 50 operations by default
	int navigationTreeFontSize(int fallback);   // the tree's own font size when not stored
	QString defaultSkyboxHDRI();                // preset folder name, empty = none
	QString defaultSkyboxLDRI();

	// Tutorial launcher: "ask" (default), "dialog" or "browser"
	QString tutorialDisplayMode();
	void setTutorialDisplayMode(const QString& mode);
	void setTutorialLauncherPrompt(bool show);   // the Settings "show tutorial launcher" check box

	bool navigationPanelPinned();               // shared by all documents, default pinned
	void setNavigationPanelPinned(bool pinned);

	// Classic layout, Windows: the document tabs sit in the title bar, Chrome style (off by default).
	bool documentsInTitleBar();
	void setDocumentsInTitleBar(bool inTitleBar);
}