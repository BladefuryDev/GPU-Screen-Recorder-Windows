// The one place the version lives. Read by the app (main.cpp), its file
// properties (gsr-win.rc), and build_all.ps1 (widget package + installer).
// Bumping GSR_VERSION_STR on main makes the release workflow publish it.
#pragma once

#define GSR_VERSION_MAJOR 0
#define GSR_VERSION_MINOR 4
#define GSR_VERSION_PATCH 0
#define GSR_VERSION_STR "0.4.0"

// GitHub "owner/repo" whose Releases the app checks for updates. Empty = no check.
#ifndef GSR_UPDATE_REPO
#define GSR_UPDATE_REPO "BladefuryDev/GPU-Screen-Recorder-Windows"
#endif

#define GSR_WIDEN2(x) L##x
#define GSR_WIDEN(x) GSR_WIDEN2(x)
#define GSR_VERSION_WSTR GSR_WIDEN(GSR_VERSION_STR)
