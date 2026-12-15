# Files and storage

Open **Files** from the desktop. The session starts with a C drive and four protected folders, Apps, Documents, WinApps and Recycle. Changes live in RAM unless you prepare a separate Infinity data disk. The boot image itself does not store changes.

## Working with files

* Double-click a row or press Enter to open it. Backspace goes up one level. Scroll with the scrollbar, wheel events, arrow keys, Page Up/Down or Home/End.
* Use **Find**, Ctrl+F or F3 for a live name search through the current folder and descendants. Selecting a match shows its full path in the status bar. Esc clears the search. Ctrl+L focuses the path field. Ctrl+A clears a focused field. Type a path and press Enter. Both slash directions work, including `../`.
* **+Folder** or Ctrl+N creates a folder. **+Text** creates a file and opens it. F2 renames the selection. Press Enter or **OK** after typing the name.
* Use Copy/Cut and Paste or Ctrl+C/X/V, including for folder trees. Paste copies into the displayed folder. A conflicting copy gets a numbered prefix. A conflicting move fails. Folder copies roll back if there are too few slots.
* Delete sends the selection and all its descendants to Recycle. Open **Bin** and double-click to restore an item. If its old parent was removed or recycled, the item returns to Documents. Resolve name conflicts at the destination before retrying. **Delete forever** and **Empty bin** require confirmation. Removed bytes may remain in earlier disk snapshots.
* There are 160 entries including the root, folders, initial apps and recycled entries. Each file holds up to 32 KiB. Each component has up to 39 bytes. A complete path has up to 255 bytes. Names use ASCII case folding and preserve high bytes. The registry has 48 case-insensitive string keys up to 47 bytes, each with a value up to 127 bytes. Use the DOS prompt's REG commands to read and set values.

## Read-only imports

Open a destination folder in **Files**, then choose **3.5 inch** or **CD-ROM**. Open a directory to descend. Open a file to copy it into RAM. The file must fit in 32 KiB and have a unique name in the destination. **Up** returns to a parent folder and **Return to RAM** or Esc exits. Reload after changing media. A hardware read can take several seconds before it succeeds or times out.

The diskette browser supports a 1.44 MB FAT12 layout with 8.3 names. The CD browser supports plain ISO 9660 primary volumes with 2,048-byte logical blocks and contiguous files. Extensions such as Joliet and Rock Ridge are ignored. The browser limits traversal to 15 subdirectories, 64 directory sectors per level and 160 entries per listing. A truncated listing displays a notice. These are file imports, without direct execution from media or live CD access by applications.

## Optional dedicated data disk

This feature uses a separate legacy primary ATA master with 512-byte logical sectors, LBA addressing, cache flush support and at least 16 MiB. The boot drive can be a floppy, CD or a separate BIOS boot device. There is no AHCI or NVMe path here.

1. Generate a blank **file** with `python3 tools/volume.py infinity-data.img`. The script creates a new 16 MiB file and refuses to overwrite an existing path.
2. Only use a spare disk set aside exclusively for Infinity. Preparing a physical disk with the raw image destroys its previous partitioning and data. Verify the target independently, keep backups and disconnect unrelated disks. The marker goes at the start of the whole disk. A file copied into a filesystem or partition will not be detected.
3. Boot with that disk attached. Look for a volume trace reporting blank media or a verified snapshot. Save open documents in each application, then click **Save disk** in Files. Wait for the success message. A clean shutdown or restart also attempts a snapshot. Power loss before the first successful snapshot may lose all session changes.
4. Check the next boot's trace and verify a saved file and registry value. If the disk cannot be verified, the system operates from RAM and declines to save. Back up the disk separately before recovery attempts.

Two matching markers at sectors 0 and 32767 carry a unique 16-byte volume identity. Snapshot slots begin at sectors 1 and 12289. Each slot occupies 12288 sectors. Before a save the driver rechecks the markers, drive model, serial number and both slot headers. A blank volume requires two zeroed headers. Otherwise a validated snapshot must have loaded at boot. Only the inactive slot is written. The old header there is invalidated and flushed before the payload, and a final flush commits the new header. The loader checks CRC-32, metadata structure, ancestry, lengths and names, and tries the older snapshot if the latest is invalid. If a read error forces fallback, writes are disabled for that session. CRC-32 detects accidental corruption. It provides no protection against forgery. Use trusted, stationary media only.

## Verification scope

Run `sh tests/files.sh` from the source directory. The native host tests exercise the tree, UI events, registry, sector parsing, malformed inputs, image markers, capacity, interrupted saves and fallback using memory buffers with injected I/O failures. No physical drive or power-loss test was performed here. Correctness on specific controllers and disks still requires bare-metal testing.

To move an item with the mouse, drag its row onto a visible destination folder in the same Files list and release. The Bin, removable media, and protected entries are excluded from drag moves. Use Cut and Paste for a folder outside the current view.
