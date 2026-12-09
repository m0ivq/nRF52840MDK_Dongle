# USB credential keyboard

Firmware for the **Makerdiary nRF52840 MDK USB Dongle** (the USB stick with an `M` on its case). The dongle starts dark and ignores short presses. Hold the button for one second to arm it; the blue LED turns on. While armed, a single tap types `PASSWORD` then Enter after the 450 ms double-tap window expires. Two short presses, released within 450 ms of each other, type `USERNAME`, Tab, `PASSWORD`, then Enter into the active application. It disarms and turns dark 20 minutes after arming. The first tap of a double tap never types the password on its own.

## Set up

1. Use a [Zephyr SDK and west environment](https://docs.zephyrproject.org/latest/develop/getting_started/index.html). A local Zephyr 4.5.0 environment is installed in `.zephyr-env`, with Python 3.15 tools in `.venv315`. Both directories are ignored by Git.
2. Copy `credentials.example.h` to `credentials.h` and set both string values. The private file is excluded from Git. Use C string escaping for `"` and `\\`.
3. In VS Code, press **Ctrl+Shift+B** and choose **Build nRF52840 dongle UF2**. The included task uses the local Python 3.15 and Zephyr installation. From a separate Zephyr environment, `west build -b nrf52840_mdk_usb_dongle/nrf52840 -d build .` also works.
4. If tapping the button resets the dongle, first double tap it to open the UF2 drive and copy `pselreset_erase_dongle.uf2` to that drive. This [Makerdiary repair image](https://github.com/makerdiary/nrf52840-mdk-usb-dongle/blob/master/examples/nrf5-sdk/pselreset_erase/hex/pselreset_erase_dongle.uf2) clears the persistent reset-pin setting so P0.18 becomes a GPIO. Wait for the repair image to finish, then unplug the dongle.
5. Hold the button while plugging the dongle back in, then release it when the UF2 drive appears. Copy `build/zephyr/zephyr.uf2` to the drive. The drive should disappear as the application starts.
6. Focus a harmless text editor, hold the button for one second, then test single and double taps before using a login form.

**Flashing red** reports a startup error: count flashes between pauses (1 = HID device unavailable, 2 = HID registration failed, 3 = USB setup failed, 4 = USB enable failed, 5 = button GPIO failed). **Blue** means the dongle is armed. **Green** during a tap means the firmware is sending keys; a brief **red** light means the configured text could not be sent. No light after a normal plug-in is expected. UF2BOOT is only expected in bootloader mode, not while the keyboard application is running. Test directly in a laptop USB port if a hub or dock does not enumerate the dongle.

The button is wired to P0.18, which is shared with reset. The reset-versus-GPIO choice is stored in UICR, outside normal application flash. Zephyr's stock board file requests nRESET on that pin; `app.overlay` explicitly removes that setting. The repair UF2 is needed if button taps currently reset the dongle. Use the **newly rebuilt** application UF2 after repair; older builds still contain the reset-pin board setting. To return to the UF2 bootloader after repair, hold the button **while plugging the dongle in**. See [Makerdiary's UF2 instructions](https://wiki.makerdiary.com/nrf52840-mdk-usb-dongle/programming/uf2boot/).

The key map uses **US keyboard positions** for most printable ASCII, but sends `#` using the dedicated key on a **UK keyboard layout**. For compatibility with the current private configuration, a `£` character also sends that same `#` key. Other symbols may differ between host layouts; verify the exact result in a text editor. Credentials are stored as readable text in the firmware flash, so anyone with physical access to the dongle may be able to extract them. Keep the dongle secure.

