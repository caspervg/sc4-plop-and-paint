#pragma once

// Makes the Windows console show the UTF-8 that the CLI logs; does nothing elsewhere.
void UseUtf8Console();

// True when the console window closes with this program, as after a double-click in Explorer.
bool OwnsConsole();
