# Desktop TV menu

CMake bundles the HTML, JavaScript, setting definitions and compiled Tailwind CSS in the executable. To regenerate the stylesheet after changing the sources, run `npm ci` and `npm run build` in this directory. Commit the updated `build.css` with its sources.

The macOS host uses system WebKit. Desktop builds with Qt WebEngine Widgets and WebChannel use a child WebEngine view. Builds without a web host use Qt Quick Basic controls. Every host shares Chiaki’s console, input and streaming backends.

During playback, the overlay occupies the bottom or side of the video window. The source frames go directly to libplacebo. Preset, fine detail, framing and custom rendering changes can be tried with Show original, Keep and Undo. Closing the panel discards the current trial. Framing mode is session-specific. Volume, microphone and statistics controls apply directly.
