# BCM package directory

Keep the three authorized supplier files in this directory. Check their provenance and compatibility before use.

| Default name | Purpose |
| --- | --- |
| `fls_ram_drv.s19` | RAM flash driver |
| `ApplicationPackage.s19` | BCM application image |
| `templete.dll` | Windows x86 cdecl supplier library exporting `GenerateKeyEx` or `_GenerateKeyEx` |

The spelling of `templete.dll` is intentional. To use a different name, edit the corresponding field in
[`FlashPackage`](../../workflows/BcmFlashWorkflow.ps1). Both images can use S-Record or Intel HEX.
A separate [local ignore rule](../.gitignore) excludes package contents except this guide.
It cannot remove files already tracked by Git.

Read the [BCM workflow guide](../../BcmFlash.md) before connecting hardware.
