# BCM package directory

[Workflow guide](../../workflows/BcmFlash.md) · [Workflow definition](../../workflows/BcmFlashWorkflow.ps1) · [Application guide](../../README.md)

The BCM workflow reads authorized local resources from `Application/packages/BCM/`. Its `FlashPackage` table defines these case-sensitive names for portable use.

| Field         | Default file      | Purpose                                |
| ------------- | ----------------- | -------------------------------------- |
| `Driver`      | `flashdriver.s19` | RAM-resident flash driver              |
| `Application` | `application.s19` | Application firmware                   |
| `Algorithm`   | `BCM1.dll`        | Approved Windows x86 security provider |

Obtain all three files from the approved supplier. Check provenance, target hardware, software compatibility and file integrity independently. Do not use a test fixture as a production package.

- Keep the images in separate files. Supported extensions are `.s19`, `.s28`, `.s37`, `.mot`, `.srec`, `.hex` and `.ihex`. The configured file names must match the package.
- A file name starts with a letter, digit or underscore. Subsequent characters can also include periods and hyphens. Paths are rejected.
- The provider must expose the expected x86 cdecl interface. A successful header check does not establish trust or compatibility.
- `-ConfigDir` changes the route profiles only. It does not move the package directory.

From the repository root, run this offline check before connecting equipment.

```powershell
.\Application\UdsClient.ps1 -Mode Validate -Workflow BcmFlash
```

Missing files fail validation. Review every planned address range and any warnings using the [workflow checklist](../../workflows/BcmFlash.md#review-the-memory-plan).

The [package ignore rules](../.gitignore) exclude local resources from ordinary Git adds. They do not protect already tracked files, forced adds, manual archives or logs. Before publishing, run `git ls-files Application/packages` and review the result.
