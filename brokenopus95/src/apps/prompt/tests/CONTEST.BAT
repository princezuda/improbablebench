@echo off
rem Boot test for the console and the Infinity 95 Prompt (tools/contest.sh)
echo === 1. dir of C:\
dir C:\
echo === 2. md, cd into a nested dir, cd ../ and cd
C:
cd \
md \WORK\ALPHA\BETA
cd \WORK\ALPHA\BETA
cd
cd ../
cd
cd ..\..
cd
cd work/alpha/beta
cd ..\..\..
cd
cd /d C:\WORK
echo === 3. copy, ren, del
echo first line> one.txt
echo second line>> one.txt
type one.txt
copy one.txt two.txt
copy one.txt+two.txt both.txt
ren two.txt three.txt
dir /b
del one.txt
del *.txt
dir /b
echo === 4. batch with FOR, IF, GOTO and %%1
call C:\TESTS\ARGS.BAT red green "blue sky"
echo === 5. SET and ECHO %%VAR%%
set GREETING=Hello from SET
echo GREETING is [%GREETING%]
set GREETING=
echo GREETING now [%GREETING%]
echo === 6. redirection and pipes
dir C:\INFINITY > C:\WORK\LIST.TXT
find "SYSTEM" C:\WORK\LIST.TXT
dir C:\INFINITY | find "SYSTEM"
echo zebra> C:\WORK\S.TXT
echo apple>> C:\WORK\S.TXT
echo mango>> C:\WORK\S.TXT
sort < C:\WORK\S.TXT
type C:\WORK\S.TXT | sort /R | find /N "a"
echo === 7. a bad command name
thisisnotacommand
nosuchprog.exe /x
echo errorlevel after the bad command: %ERRORLEVEL%
echo === 8. errorlevel from a child
find "nothing-matches-this" C:\WORK\S.TXT > NUL
if errorlevel 1 echo find returned errorlevel 1
C:\INFINITY\PROMPT.EXE /C exit 7
if errorlevel 7 echo child exit code 7 seen as errorlevel 7
if not errorlevel 8 echo and it is below 8
echo === 9. utilities
tree C:\WORK /A
xcopy C:\TESTS C:\WORK\COPY\ /Y /Q
attrib +R C:\WORK\COPY\ARGS.BAT
attrib C:\WORK\COPY\ARGS.BAT
del C:\WORK\COPY\ARGS.BAT
attrib -R C:\WORK\COPY\ARGS.BAT
echo y| choice /C:yn Continue
echo choice returned %ERRORLEVEL%
mem | find "Total"
ver
vol
echo === 10. console API
CONAPI.EXE
echo CONAPI exit code %ERRORLEVEL%
echo === 11. clean up
cd \
rd /s /q C:\WORK
if not exist C:\WORK\NUL echo C:\WORK removed
echo === end of test
