# WSA-Next 0.2.3 — NFC bridge preview

This fork adds NFC-over-PC/SC support for WSA.

## Included
- Windows x64 and ARM64 MSI installers and portable ZIP packages
- Android 15 NFC AIDL HAL for x64 and ARM64
- PC/SC reader discovery and APDU forwarding over the existing WSA Hyper-V socket bridge
- Patched Android `system_ext.vhdx` component images and matching manifests

## Image provenance
The Android system, product, vendor, kernel, initrd and Windows package components are reused from the upstream WSA-Next Android 15 releases. Only `system_ext.vhdx` is modified to add the NFC HAL service, VINTF declaration, SELinux integration and NFC feature declaration. No full AOSP build is required.

## Limitations
- This is an unsigned development build; it does not carry the upstream publisher signature or signed manifest catalog.
- The virtual NFC-A tag uses synthetic UID/ATS values. APDU exchanges are forwarded to the selected Windows PC/SC card.
- Actual card behavior depends on whether its contact and contactless interfaces expose compatible applications and APDUs.
