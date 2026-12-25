// Copyright (c) 2026 OldGuyDevelopment

#pragma once

/**
 * crash_note  –  remembers why the last crash happened
 *
 * A bridge in the field has no serial cable.  The panic handler hook keeps
 * reason, task and code addresses in RTC memory, which survives the restart;
 * crash_note_log() writes them to the log (and so to GET /logs).
 */

/** Log the reset reason and, after a crash, the note.  Call once at boot. */
void crash_note_log(void);
