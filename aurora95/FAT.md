# Importing a file from a FAT disk

Open Run and enter a command such as `import /Inbox/Summer notes.txt`. Keep the command name lowercase. The remainder of the line is the path, so spaces do not need quotes. The importer copies one file into Documents on the session volume and opens its location in File Explorer. A duplicate destination name stops the operation. The status bar and trace log give the result.

## Physical setup

Use a legacy IDE controller in compatibility mode. The importer selects the **secondary channel slave** at I/O base 0x170, device 1. This is separate from floppy and ATAPI support. The device must expose LBA28 and 512-byte logical sectors. Only IDENTIFY DEVICE and READ SECTORS are issued. FAT storage receives no write, format or reset command. Copying a file into the session does not execute it.

The volume may begin at sector zero or occupy an MBR primary partition of type 04, 06, 0E, 0B or 0C. The first supported volume that passes the layout checks is used. The entire partition must fit inside the addressable first 128 GiB. No extended partitions, GPT, exFAT or AHCI support.

## Name and size limits

- Start paths at the root, using forward slashes or backslashes. A leading D drive designator is optional. Directory shortcuts using dot components are rejected.
- Use the 8.3 alias or a checksum-matched VFAT name. CP437 characters are supported, with case folding for ASCII letters. An unrepresentable name is accessible through its short alias. Names longer than 39 bytes use the alias in Documents.
- File size is limited by the session volume to 32 KiB. The importer validates the entire chain and stages the bytes before creating a new entry.
- Each import runs synchronously with bounded hardware polling, a 1,024-read budget and a three-second tick deadline. Very large directories and slow drives can exceed these limits.

## Test coverage

Run `sh tests/fat.sh` from the source directory. Native synthetic sector fixtures cover the FAT16 fixed root, FAT32 active table selection, high clusters, MBR bounds, fragmented data, long names spanning directory clusters, checksum mismatch, CP437, duplicate destinations, malformed chains and read failures. The tests use address and undefined behavior sanitizers. They perform no physical disk I/O. Actual IDE hardware remains unverified.
