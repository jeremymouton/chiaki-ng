# Desktop TV menu

CMake bundles the HTML, JavaScript, setting definitions and compiled Tailwind CSS in the executable. To regenerate the stylesheet after changing the sources, run `npm ci` and `npm run build` in this directory. Commit the updated `build.css` with its sources.

The macOS host uses system WebKit. Desktop builds with Qt WebEngine Widgets and WebChannel use a child WebEngine view. Builds without a web host use Qt Quick Basic controls. Every host shares Chiaki’s console, input and streaming backends.

The compact launcher focuses the selected console’s connection action. Four shortcuts open Stream, Picture, Sound and Controls beneath it. Settings opens a horizontal category menu. Picture includes a local, silent sample for trying fine detail before connecting. The sample uses an image filter, and reduced-motion users see a still frame. Asset credits and the font license are in `assets/`.

From the launcher, **Stream** opens resolution, frame rate, bitrate and codec choices for the selected connection. Select a rate in Mbps or use **Custom…** for an exact value. Stream settings apply on the next connection.

During playback, open **Picture…** in the upper-right corner or use **⌘O** on Mac. The **Picture** tab has preset choices and fine detail. **Motion** on supported Macs shows frame-generation targets and methods. Select a choice to preview it, or use **[ / ]** on a keyboard or **L1 / R1** on a controller to cycle presets or methods on the respective tab. **More** contains framing, advanced picture controls and the side-panel layout.

**Compare filters** reveals the unfiltered source on the left and the preview on the right. Drag the divider in the video or adjust the slider below the settings with Left and Right. The slider stays available while you edit a setting. Both sides share framing and display output. On Apple Silicon the original side holds the matching source image during frame generation. Choose **Magnify 3×** to see the same spot enlarged in both panes. Click or drag on the video, or select **Move spot**, use the directional buttons, then press Select. **Freeze detail** holds a decoded frame in the panes. You can move the spot or edit a filter while the game and audio continue.

**Hide controls** returns input to the game with your trial active. Reopen Picture to return to the same settings, split position and frozen sample. **Show saved** previews your saved picture and motion settings. **Keep** saves the trial and resumes play. **Undo** resets it while the panel stays open. **Discard** restores the saved settings and resumes play. Disconnecting also discards an uncommitted trial. Framing applies to the current session.

**FPS** toggles a readout in the upper-left corner. It starts off by default, remembers your choice and stays visible when you resume. Video FPS counts distinct stream images rendered per second, including generated frames. Stream FPS counts incoming decoded frames, including repeats sent by the console. On Mac, Generated FPS counts interpolated images delivered to the renderer. The HUD also shows bitrate, packet loss, queue depth and pending time. Volume and microphone controls apply immediately.

On Apple Silicon, **Picture → Frame generation** sets a target for 30 fps games. During play, the target on the **Motion** tab applies immediately and is saved with **Keep**. The default is Off. The Metal interpolator adds about 40 ms of video buffering and limits the target to a whole multiple of 30 supported by the active display. It also works when a 60 fps stream repeats each game frame twice. It supports 8-bit and 10-bit 4:2:0 video through 1080p before spatial upscaling. The PS5 continues processing the game and input at its original rate.
