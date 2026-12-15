@echo off
rem Ctrl+C in a batch file: CONAPI /BREAK presses Ctrl+C on this console
rem and then answers Y to "Terminate batch job (Y/N)?"
echo before the Ctrl+C
CONAPI.EXE /BREAK Y
echo THIS LINE MUST NOT APPEAR: the batch should have been ended
