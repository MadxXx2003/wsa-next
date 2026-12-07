// WSA-Next © 2026 Marek Wesołowski - wesmar
// Windows files to an Android app as Android shares files (github.com/wesmar/wsa-next/discussions/93).
// Explorer's "Send to > Android app" runs WSA-Next.exe share <file>... with every selected file in
// one process. A menu of the Android apps (WSA's Start menu entries, also those WSA-Next moved, with
// WSA's icons of them) opens at the mouse pointer, and the chosen app gets the files through
// WsaClient /share (Install::ShareWithAndroidApp). With --package <package> they go to that app at
// once, without the menu (scripts). Not elevated, no console.
#pragma once

namespace WN::Ui {

// `argv`: the arguments after "share". Exit code: 0 handed over, 1 failed (said in a message box),
// 2 the menu was closed without a choice.
int ShareWithAndroid(int argc, wchar_t** argv);

}  // namespace WN::Ui
