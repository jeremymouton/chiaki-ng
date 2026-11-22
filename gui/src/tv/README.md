# Desktop TV menu

CMake bundles the HTML, JavaScript, setting definitions and compiled Tailwind CSS in the executable. To regenerate the stylesheet after changing the sources, run `npm ci` and `npm run build` in this directory. Commit the updated `build.css` with its sources.

The macOS host uses system WebKit. Desktop builds with Qt WebEngine Widgets and WebChannel use a child WebEngine view. Builds without a web host use Qt Quick Basic controls. Every host shares Chiaki’s console, input and streaming backends.

The Cinema launcher focuses the selected console's connection action. Settings opens a horizontal category menu. Picture includes a local, silent sample for trying fine detail before connecting. The sample uses an image filter, and reduced-motion users see a still frame. Asset credits and the font license are in `assets/`.

During play, Fine detail opens in a floating strip over the native video. More controls includes render presets, framing, advanced picture settings, and the optional side panel. Show saved switches the whole frame between the saved and trial settings. Compare filters opens a movable divider with the unfiltered source on the left and the active filters on the right. Both sides share framing and display output. On Apple Silicon, generated frames keep the matching real source image for the left side. Drag the line in the video or focus the slider and press Left or Right. Keep saves the trial and resumes play. Undo resets the trial, and Resume or Back discards it. The actual stream goes through libplacebo. Framing mode lasts for the session. Volume, microphone and statistics controls apply directly.

On Apple Silicon, **Picture → Frame generation** sets a target for 30 fps games. During play, **More controls → Motion** changes and saves it immediately. The default is Off. The Metal interpolator adds about 40 ms of video buffering and limits the target to a whole multiple of 30 supported by the active display. It also works when a 60 fps stream repeats each game frame twice. It supports 8-bit and 10-bit 4:2:0 video through 1080p before spatial upscaling. The PS5 continues processing the game and input at its original rate.
