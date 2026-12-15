# Infinity BASIC

Infinity BASIC compiles a QBasic-style integer dialect into small, self-contained Infinity bytecode programs. The compiler, runtime and editor run inside the desktop. An original game called **Rain** opens as editable source on a fresh system.

## First run

1. Open BASIC and press **F5**. Catch the drops using A and D. Each catch speeds up the next drop. Three misses end the game, and twelve catches win. Q quits.
2. Press **Esc** to return to the source. Try changing the speed by editing the number after `WAIT`.
3. Use **Shift+F2** to save a copy under a new name in Documents. Type a filename and press Enter. The editor adds `.bas` if needed.
4. Press **F6** to build. Open the new `.ibc` in Apps. The compiled file runs independently of its source. Building again replaces the same application's bytecode.

Documents also contains `Guess.bas`, a number guessing game using `INPUT`. Open a `.bas` file from Files to edit it. Save modifications before opening another source file. Only one editor and runtime are active at a time.

| Shortcut | Action |
| --- | --- |
| F1 | Toggle the language reference |
| Ctrl+N | New document. Repeat to discard edits when prompted. |
| F2 or Ctrl+S | Save the source under its current name |
| Shift+F2 | Save a new copy in Documents |
| F5 | Compile the current buffer and run, or resume a paused program |
| F6 | Compile to Apps without changing the saved source |
| F8 | Start paused, pause a running program, or step one physical line |
| Esc | Stop execution and return to the editor |
| Home, End, Page Up, Page Down | Navigate the source |
| Ctrl+Home, Ctrl+End | Jump to the start or end of the document |

Errors identify the physical source line. During a runtime error, Esc returns to that line for programs compiled in the editor. The system trace records the fault, instruction offset, stack depth and active GOSUB calls. F8 follows a source line up to its first yield, line change or instruction budget. Wait for a pending timer or supply requested input before stepping again.

## Try a short program

Choose **New**, type this code, and press **F5**.

```basic
SCREEN 13
RANDOMIZE TIMER
DO
  X = RND(320)
  Y = RND(200)
  CIRCLE (X,Y), 2 + RND(18), 1 + RND(15)
  WAIT 40
LOOP UNTIL INKEY$ <> ""
```

## Language reference

- Source is case insensitive outside strings. Use apostrophe or `REM` comments, colons between statements and double quotes around strings. A doubled double quote inserts a literal quotation mark.
- Variables hold signed 32-bit integers or short strings. Use `$` for text input variables. Assignment supports optional `LET`. `DIM A(99)` creates an integer array indexed 0 through 99.
- Arithmetic supports `+`, `-`, `*`, `/`, `\`, `MOD` and nonnegative integer exponents with `^`. Both division operators truncate toward zero. Integer overflow wraps. Comparisons support `=`, `<>`, `<`, `>`, `<=` and `>=`. True is −1 and false is 0. `AND`, `OR`, `XOR` and `NOT` are bitwise. String addition concatenates.
- Numeric functions include `ABS`, `SGN`, `INT`, `SQR` (integer square root) and `VAL`. `TIMER` returns uptime in seconds. `RANDOMIZE TIMER` seeds the generator. `RND(N)` and the common `INT(RND * N)` idiom produce integers from 0 through N−1 for positive N. Bare `RND` uses a bound of 32768.
- String functions include `LEN`, `STR$`, `ASC`, `CHR$`, `LEFT$`, `RIGHT$`, `MID$(s$,start,count)`, `LCASE$`, `UCASE$`, `STRING$(count,c)` and `SPACE$(count)`. Strings use single-byte characters and terminate at byte zero. `INKEY$` consumes an ordinary character or returns an empty string. Special desktop keys stay with the editor.
- `PRINT` and `?` support semicolons and eight-column comma stops. `INPUT "Name"; N$` reads one line. `LOCATE row,column` addresses a 40 × 18 text overlay using one-based coordinates. `COLOR foreground,background` affects subsequent text. `CLS` clears text and graphics.
- Control flow includes single-line and block `IF ... THEN ... ELSE ... END IF`, `FOR ... TO ... STEP ... NEXT`, `WHILE ... WEND`, `DO ... LOOP` with optional `WHILE` or `UNTIL` at either end, `EXIT DO`, `EXIT FOR`, `GOTO`, `GOSUB`, `RETURN`, `END`, `STOP` and `SYSTEM`. Jump destinations may be numeric line labels or names followed by a colon.
- `SCREEN 13` clears the 320 × 200 indexed-color surface. Supported drawing statements are `PSET (x,y),c`, `LINE (x1,y1)-(x2,y2),c` with optional `,B` or `,BF`, and `CIRCLE (x,y),radius,c`. Use `POINT(x,y)` to read a pixel. The palette has sixteen classic colors followed by a 3-3-2 RGB mapping. Coordinates outside the surface are clipped, with large inputs bounded for predictable execution.
- `SLEEP n` uses seconds. `WAIT n` uses milliseconds rounded up to a system tick. `SLEEP` alone or a nonpositive delay waits for a key. `BEEP` and `SOUND frequency,duration` play PC speaker tones, yielding for their duration. Frequency is limited to 37–20000 Hz and duration to 1–100 units of 55 ms.

## Compatibility and limits

This is an original language subset. It lacks floating point, modules, file I/O, memory access, hardware port commands and many other statements from historical BASIC systems. Existing programs may require porting. The compiler emits Infinity bytecode for this runtime only.

A source file can contain 32 KiB. Compiled programs have fewer than 3000 instructions plus a 2048-byte literal pool. There are 128 scalar slots including loop temporaries, eight arrays of up to 1024 integers, 128 labels, 32 nested blocks, a 64-value expression stack and 64 GOSUB frames. Strings hold 95 bytes. The loader validates instruction types and operand ranges. The runtime checks stack and array accesses and yields on a bounded work budget.

Run `sh tests/basic.sh` from the source tree for native compiler, runtime, sample program, editor, loader and malformed-input tests. The test harness substitutes memory storage and checks calls to the speaker interface. Physical input, sound and display require separate hardware testing.
