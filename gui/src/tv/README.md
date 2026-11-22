# Desktop TV menu

CMake bundles the HTML, JavaScript, setting definitions and compiled Tailwind CSS in the executable. To regenerate the stylesheet after changing the sources, run `npm ci` and `npm run build` in this directory. Commit the updated `build.css` with its sources.

The macOS host uses system WebKit. Desktop builds with Qt WebEngine Widgets and WebChannel use a child WebEngine view. Builds without a web host use Qt Quick Basic controls. Every host shares Chiaki’s console, input and streaming backends.

The Cinema launcher focuses the selected console's connection action. Settings opens a horizontal category menu. Picture includes a local, silent sample for trying fine detail before connecting. The sample uses an image filter, and reduced-motion users see a still frame. Asset credits and the font license are in `assets/`.

During playback, open **Picture…** in the upper-right corner. On macOS you can also choose **Stream → Live picture…**. Fine detail, Picture preset and Frame generation (on supported Macs) open over the playing video. **More settings** contains framing, advanced picture settings by category, and stream controls including the side-panel layout.

**Compare filters** reveals the unfiltered source on the left and the preview on the right. Drag the divider in the video or adjust the slider below the settings with Left and Right. The slider stays available while you edit a setting. Both sides share framing and display output. On Apple Silicon the original side holds the matching source image during frame generation. **Show saved** previews the saved picture across the whole frame. **Keep** saves your picture changes and resumes play. **Undo** restores the saved picture. **Resume** discards pending picture changes. Back returns one level at a time. Framing applies to the current session.

**FPS** toggles a readout in the upper-left corner. It starts off by default, remembers your choice and stays visible when you resume. Video FPS counts distinct stream images rendered per second, including generated frames. Stream FPS counts incoming decoded frames, including repeats sent by the console. On Mac, Generated FPS counts interpolated images delivered to the renderer. The HUD also shows bitrate, packet loss, queue depth and pending time. Volume and microphone controls apply immediately.

On Apple Silicon, **Picture → Frame generation** sets a target for 30 fps games. During play, select **Frame generation** directly in Live picture. Changes apply immediately and persist. The default is Off. The Metal interpolator adds about 40 ms of video buffering and limits the target to a whole multiple of 30 supported by the active display. It also works when a 60 fps stream repeats each game frame twice. It supports 8-bit and 10-bit 4:2:0 video through 1080p before spatial upscaling. The PS5 continues processing the game and input at its original rate.
