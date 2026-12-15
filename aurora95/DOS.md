# DOS command interpreter

Run DOS, then press F1. Commands and names ignore ASCII case. Arrow keys,
Home, End, Delete and Backspace edit the active line. Esc clears it. Up and
Down navigate 32 lines of command history. F3 recalls the last command.
PgUp, PgDn and wheel scrolling review up to 512 logical lines. Output wraps
again when the window size changes. CHARMAP shows the CP437 glyph grid.
DOS logs command lines before variable expansion, including SET arguments.
Use LOG DOS, LOG SYS or LOG FAULT to read the system's separate logs.

Try the following in a fresh session.

    cd Documents
    md "My folder"
    cd "My folder"
    echo First line > example.txt
    echo Second line >> example.txt
    copy example.txt ../copy.txt
    cd ../
    dir *.txt /b
    type copy.txt
    del copy.txt
    restore copy.txt
    edit copy.txt
    cd \
    dir WinApps
    start Relay
    reg set music.style "electro pop"
    reg get music.style
    beep 440 250
    ip
    uptime

CD supports either slash, including CD ../ and CD.. . DIR supports ? and *
in the final component. TREE displays folders with CP437 box-drawing
characters and TREE /F includes files. FIND text file shows lines matching
a case-insensitive substring. IMPORT D:/folder/file copies a single file
from the FAT16/32 reader to Documents if the device is available. COPY and MOVE take a source and a destination.
REN accepts a source and a new leaf name. RD recycles an empty folder.
Only Bin performs permanent deletion. ECHO supports > for replacement and >>
for appending CRLF lines. EDIT and BASIC can create an empty file.

Applications and documents open through the shell. Bare names are searched
in the current directory, Apps and WinApps, including BAT, IBC, APP, BAS,
COM and EXE suffixes. A matching suffix alone does not make a binary
compatible. DOS here is a command interpreter. It provides no CPU emulation,
BIOS calls or real-mode program environment. DNS and PING invoke the network
driver asynchronously. A zero immediate status means the request was queued.

## Batch files

Use EDIT hello.bat and save the following. Then run HELLO "hello world".

    @echo off
    rem Arguments use double quotes for spaces
    set message=%1
    if exist greeting.txt goto done
    echo %message% > greeting.txt
    :done
    type greeting.txt
    pause

SET lists variables. SET key=value defines one, SET key= removes it.
Expansion supports %0 through %9, %CD%, %ERRORLEVEL%, %key% and %% for a
literal percent sign. IF [NOT] EXIST path GOTO label and IF [NOT] ERRORLEVEL
number GOTO label are supported. ERRORLEVEL tests greater than or equal.
GOTO EOF and EXIT end the batch. Ctrl+C cancels execution. A snapshot of up
to 16 KiB runs one line per desktop timer event, limited to 4096 steps.
Command lines allow 255 bytes after expansion and up to 16 words. There is no
nesting, pipe syntax, general redirection, or arbitrary IF command body.
The console and environment live in RAM.
