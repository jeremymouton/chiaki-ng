# Desktop TV menu

CMake bundles the HTML, JavaScript, setting definitions and compiled Tailwind CSS in the executable. To regenerate the stylesheet after changing the sources, run `npm ci` and `npm run build` in this directory. Commit the updated `build.css` with its sources.

The macOS host uses system WebKit. Desktop builds with Qt WebEngine Widgets and WebChannel use a child WebEngine view. On Windows with the Vulkan renderer, the view and the Live picture button are owned windows that follow the main window, because the Vulkan swapchain covers child windows; the view renders with Direct3D 11. Builds without a web host use Qt Quick Basic controls. The Android TV build loads the same page in a WebView. Every host shares Chiaki’s console, input and streaming backends.

## Layout

A rail on the left lists the sections: **Play**, **Picture**, **Motion**, **Stream**, **Sound**, **Controls**, **Consoles** and **General**, limited to what the host supports. The pane beside it shows one list of rows for the selected section.

- Up and Down move within the rail or the pane. Right or Select enters the pane; Left or Back returns to the rail.
- Moving over a row never changes it. Select opens the row: a list of choices, or an adjuster where Left and Right (or − and +) change a number and exact values can be typed. A switch flips when selected. During play a list stays open after a choice, so several can be tried.
- L1/R1, or Page Up/Page Down, change section on the launcher.
- The focused row’s explanation appears at the bottom of the pane.

The selected control carries a `focused` class set by `menu.js`. Under gamescope and in inactive windows the page is not the focused page, so `:focus` never matches there.

**Play** shows the selected console with one action (Add console, Register console, Wake and connect or Connect) and the next stream’s resolution, frame rate, frame generation and render preset. **Stream** settings are kept per console type and connection and apply on the next connection. **Picture** includes **Try live picture**, a local, silent sample for trying fine detail before connecting; the sample uses an image filter, and reduced-motion users see a still frame. **Advanced picture** opens from Picture. Asset credits and the font license are in `assets/`.

## During play

Open **Live picture** in the upper-right corner, use **⌘O** on Mac or **Ctrl+O** elsewhere, or the controller menu shortcut. The same rail and pane cover the left half of the picture: **Resume**, **Picture** (preset, fine detail, framing, advanced picture), **Motion** (frame generation target and method, FPS and stream statistics), **Sound** (volume, microphone), **Hide controls** and **Disconnect**. Changes preview immediately. With a controller the sticks keep moving the game, and L1/R1 change the preset on Picture or the method on Motion; a keyboard uses **[ / ]**.

**Compare** reveals the unfiltered source on the left and the preview on the right. Drag the divider in the video or adjust the slider with Left and Right. Both sides share framing and display output. On Apple Silicon the original side holds the matching source image during frame generation. Choose **Magnify 3×** to see the same spot enlarged in both panes. Click or drag on the video, or select **Move spot**, use the directional buttons, then press Select. **Freeze detail** holds a decoded frame in the panes while the game and audio continue.

**Hide controls** returns input to the game with your trial active. Reopen Live picture to return to the same settings, split position and frozen sample. **Show saved** previews your saved picture and motion settings. **Keep** saves the trial and resumes play. **Undo** resets it while the panel stays open. **Discard** restores the saved settings and resumes play. Disconnecting also discards an uncommitted trial. Framing applies to the current session.

The statistics readout starts off, remembers your choice and stays visible when you resume. Video FPS counts distinct stream images rendered per second, including generated frames. Stream FPS counts incoming decoded frames, including repeats sent by the console. Generated FPS counts interpolated images delivered to the renderer. It also shows bitrate, packet loss, queue depth and pending time.

## Frame generation

**Motion → Frame generation** sets a target for 30 fps games; the default is Off. It adds about 40 ms of video buffering and limits the target to a whole multiple of 30 supported by the active display. It also works when a 60 fps stream repeats each game frame twice, and supports 8-bit and 10-bit 4:2:0 video through 1080p before spatial upscaling. The PS5 continues processing the game and input at its original rate. macOS uses a Metal engine; Windows and Linux use Vulkan compute, and the Windows build adds RIFE.
