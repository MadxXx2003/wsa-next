# Local NFC HAL development on Windows

This workflow patches the system_ext.vhdx already installed by WSA-Next. It is separate from the GitHub release workflow and does not rebuild or download the Android system image.

## 1. Inject the HAL

Install these packages once from an MSYS2 UCRT64 shell:

~~~sh
pacman -S --needed e2fsprogs mingw-w64-ucrt-x86_64-qemu-image-util mingw-w64-ucrt-x86_64-python
~~~

Run the wrapper from PowerShell with the source VHDX, built HAL, and a separate output path:

~~~powershell
.\android\tools\inject-nfc-hal.ps1 "$env:ProgramFiles\WSA-Next\system_ext.vhdx" ".\path\to\android.hardware.nfc-service.wsa" ".\out\system_ext.nfc.vhdx"
~~~

The wrapper calls the existing inject-nfc-hal.sh, preserving the init service, VINTF declaration, NFC feature XML, SELinux changes, and ext4 shared-block handling used by CI. It refuses in-place modification. After checking the output, stop WSA completely and replace the installed system_ext.vhdx.

## 2. Generate and sign local metadata

The script reads release.json and wsa-next.json from the install folder. It updates system_ext.size and system_ext.sha256 from the actual installed VHDX.

It preserves each component's packedSha256 from wsa-next.json. WSA-Next uses that value to decide whether a component must be downloaded; it is not the VHDX digest. The uncompressed sha256 is the integrity hash.

~~~powershell
.\release\make-local-manifest.ps1 -PfxPath "C:\path\to\WSA-Next-signing.pfx" -RootCertificatePath "C:\path\to\WSA-Next-root.cer"
~~~

The first run downloads Microsoft's Microsoft.Windows.SDK.BuildTools NuGet package into the user profile cache. It includes MakeCat and SignTool without installing the full Windows SDK. The PFX password is prompted securely.

Generated files:
- out\local-server\wsa-next\manifest.json
- out\local-server\wsa-next\manifest.cat

Do not commit the PFX or password.

## 3. Serve over localhost HTTP

~~~powershell
python .\release\serve-local-manifest.py
~~~

The server exposes only:
- http://localhost/wsa-next/manifest.json
- http://localhost/wsa-next/manifest.cat

It binds to 127.0.0.1 on port 80 by default, matching Config.h. No VHDX is hosted; when installed component state matches, WSA-Next needs only these metadata files.

## Notes

- If a required component has no installed state hash, manifest generation stops instead of publishing metadata that could cause a large download.
- The injector uses MSYS2 e2fsprogs and qemu-img, not the full QEMU emulator.
- Existing .github/workflows/build.yml and release/sign-release.ps1 are unchanged.
