@echo off
echo ARGS.BAT called with %0 [%1] [%2] [%3]
if "%1"=="red" echo first argument is red
if not "%2"=="red" echo second argument is not red
if /i "%1"=="RED" echo case-insensitive compare works
for %%c in (%1 %2 %3) do echo colour: %%c
for %%f in (C:\TESTS\*.BAT) do echo batch file: %%f
goto skip
echo this line must not appear
:skip
echo after goto
shift
echo after shift %%1 is %1
if exist C:\TESTS\ARGS.BAT echo exist works
if not exist C:\NOPE.TXT echo not exist works
