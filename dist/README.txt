# SC4 Plop and Paint

This release zip includes:
- the Windows installer
- LICENSE.txt
- THIRD_PARTY_NOTICES.txt

The installer, the DLL and the Windows cache builder are signed with a Certum code signing certificate. Their
Properties window in Windows shows the signer as "Open Source Developer Casper Van Gheluwe".

Installation instructions:
- Install SC4RenderServices v0.10.2 or newer first so SC4RenderServices.dll is already present in your Plugins folder.
- SC4 Plop and Paint works with the game's built-in DirectX driver, SCD3D11 and scvk.
- SC4RenderServices project page: https://github.com/caspervg/sc4-render-services
- SC4RenderServices download page: https://community.simtropolis.com/files/file/37372-sc4-render-services/
- Install the Microsoft Visual C++ 2015-2022 Redistributables:
- x86 (required for SimCity 4 / 32-bit): https://aka.ms/vs/17/release/vc_redist.x86.exe
- The bundled cache builder is x64-only and requires 64-bit Windows. It needs no redistributable of its own.
- Playing on Linux with Wine or Steam Proton? A native Linux cache builder is available as SC4PlopAndPaintCacheBuilder-<version>-linux-x64.tar.gz on the releases page.
- Run the included SC4 Plop and Paint installer.
- The installer will ask for your SimCity 4 game root and Plugins folder, verify the SC4RenderServices dependency, and install the plugin files. If SC4RenderServices is missing, the installer will stop and tell you where to download it.
- The installer also lets you choose the thumbnail detail stored in the cache (default 132 pixels) and the thumbnail size shown in the panels (default 44 pixels, saved as ThumbnailDisplaySize in SC4PlopAndPaint.ini). The plugin scales the stored thumbnails down to the panel size.
- The installer can also run the cache builder for you. If you skip that step, run Rebuild-Cache.cmd later from Documents\SimCity 4\SC4PlopAndPaint\.
- The cache builder scans your game and Plugins folders and writes lots.cbor, props.cbor, flora.cbor and networks.cbor into your Plugins folder.
- If thumbnail rendering is enabled, it also writes lot_thumbnails.bin, prop_thumbnails.bin, flora_thumbnails.bin and network_thumbnails.bin into your Plugins folder.

Usage instructions:
- After installation, press O in game to open the Advanced Plopping & Painting dialog.
- The dialog has eight tabs: Buildings & Lots, Networks, Props, Prop Families, Flora, Flora Collections, Terrain Paint, and Decals.
- Prop and flora thumbnails reflect the active in-game season when seasonal variants are available.
- If something looks off, check <My Documents>/SimCity 4/ for the separate services plugin log output.
