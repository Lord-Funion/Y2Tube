# Optional personal display policy

Stock Y2Linux blanks the screen after 60 seconds without input. The public keep-awake request protects ongoing work while the screen is dark. A sideloaded app cannot select a different idle timeout through that interface.

[Y2Tube-keep-screen-on.patch](Y2Tube-keep-screen-on.patch) targets [Y2Linux revision 33540d7](https://github.com/SchulzCode/Y2Linux/tree/33540d7aa459a4edff937b76e9abe5f9821e899a). It removes the automatic display deadline only during a full-access foreground app session with ID `y2tube`. Power still toggles the display, holding Back exits, and other programs retain their normal timer. Leaving the screen on uses more battery.

This source patch is separate from the app installer. It requires a compatible firmware build and has only been tested at the policy level. Do not put the patch file in Apps or install it as a firmware image.

From the matching Y2Linux checkout, apply with `git apply /path/to/Y2Tube-keep-screen-on.patch`. Run the policy tests with `rustc --edition=2024 --test platform/crates/y2-platform/src/commands/session/policy.rs -o policy-tests` and `./policy-tests`. Follow Y2Linux's build and hardware validation process for the correct board before considering a firmware update.
