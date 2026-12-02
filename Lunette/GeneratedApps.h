// ---------------------------------------------------------------------------
// GeneratedApps.h — GENERATED FILE, DO NOT EDIT
//
// Produced by tools/generate_apps.py from apps/<id>/app.json.
// Any change here is lost the next time the generator runs; edit the app's
// app.json, or the generator itself, instead.
//
// Bundled in this build (2): alarm, files
// ---------------------------------------------------------------------------

#pragma once

#include "apps/alarm/AppAlarm.h"
#include "apps/files/AppFiles.h"

// One static instance each. Static, not heap: the watch has no allocator
// pressure to spare and an app that fails to construct at runtime is a
// failure mode with nowhere useful to report itself.
AlarmApp gen_alarm;
FilesApp gen_files;

// Registers every bundled app. AppManager::add() calls attach() with the
// SystemServices already handed to it, validates the id, and refuses
// duplicates — so there is nothing app-specific left to say here.
//
// Call AFTER apps.setServices() and after the core apps are added, so
// indices 0..n stay stable for the watch face and launcher.
inline void registerGeneratedApps(AppManager &apps, MenuApp &menu) {

  // Alarms — Alarms: repeat by weekday, snooze, and alarms set by apps
  int8_t i_alarm = apps.add(&gen_alarm);
  (void)i_alarm;

  // Files — Browse the watch filesystem
  int8_t i_files = apps.add(&gen_files);
  (void)i_files;
}
