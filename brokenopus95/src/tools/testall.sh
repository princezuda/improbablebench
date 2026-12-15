#!/bin/sh
# Run every opt-in self test, one boot each, and print the verdict lines.
#   tools/testall.sh            all tests
#   tools/testall.sh SELFTEST   only the named ones
# Logs land in build/testall/<NAME>.log.
cd "$(dirname "$0")/.."
mkdir -p build/testall
ALL="SELFTEST CRTTEST REGTEST NETTEST UITEST WMTEST CCTEST SHTEST QBTEST W16TEST GAMETEST SNDTEST DDTEST VIDTEST CDTEST DOSTEST DOSGAMES MSCDEX WEBTEST JOYTEST FAULTTEST FLOPPYTEST"
[ $# -gt 0 ] && ALL="$*"
for t in $ALL; do
    secs=40; extra=""; pat=""; check=""
    case $t in
    SELFTEST) pat="selftest: finished" ;;
    CRTTEST) pat="crttest: finished" ;;
    REGTEST) pat="regtest: phase 1 finished" ;;
    NETTEST) pat="nettest: finished" ; secs=60 ;;
    UITEST) pat="UITEST DONE" ;;
    WMTEST) pat="wmtest: finished" ; secs=240 ;;
    FAULTTEST) pat="FAULTTEST DONE" ; secs=180 ;;
    CCTEST) pat="CCTEST: .* passed" ; secs=60 ;;
    SHTEST) pat="SHTEST DONE" ; secs=60 ;;
    QBTEST) pat="qbtest: done" ; secs=60 ;;
    W16TEST) pat="W16TEST DONE" ; secs=100 ; check=apps/w16test/w16check.py ;;
    GAMETEST) pat="gametest: finished" ; secs=70 ; check=apps/gametest/gamecheck.py ;;
    SNDTEST) pat="sndtest.exe: finished" ; secs=45 ; check=apps/sndtest/sndcheck.py ;;
    DDTEST) pat="DDTEST: .*frames" ; extra="DDWIN.CFG" ;;
    JOYTEST) pat="JOYTEST: done" ; secs=60 ;;
    VIDTEST) pat="VIDTEST: done" ; secs=60 ;;
    FLOPPYTEST)
        python3 apps/floppytest/fdcheck.py > build/testall/FLOPPYTEST.log 2>&1
        printf '%-9s %s; %s\n' "$t" "$(grep -a 'log:' build/testall/FLOPPYTEST.log | tail -1)" \
            "$(grep -a 'RESULT:' build/testall/FLOPPYTEST.log | tail -1)"
        continue ;;
    CDTEST)
        python3 apps/cdtest/cdcheck.py > build/testall/CDTEST.log 2>&1
        printf '%-9s %s\n' "$t" "$(grep -a 'RESULT:\|passed' build/testall/CDTEST.log | tail -1)"
        continue ;;
    WEBTEST)
        sh apps/webtest/run_webtest.sh 60 >/dev/null 2>&1
        cp build/webtest.log build/testall/WEBTEST.log 2>/dev/null
        printf '%-9s %s\n' "$t" "$(grep -a 'webtest: finished:' build/testall/WEBTEST.log | tail -1 | sed -E 's/^\[ *[0-9.]+\] //')"
        continue ;;
    MSCDEX)
        sh apps/dostest/run_mscdex.sh 80 >/dev/null 2>&1
        cp build/mscdex.log build/testall/MSCDEX.log 2>/dev/null
        n=$(grep -a -c 'cdrom: ok' build/testall/MSCDEX.log); f=$(grep -a -c 'cdrom: FAIL' build/testall/MSCDEX.log)
        printf '%-9s %s checks passed, %s failed\n' "$t" "$n" "$f"
        continue ;;
    DOSGAMES)
        sh apps/dostest/run_dosgames.sh 600 > build/testall/DOSGAMES.check 2>&1
        cp build/dosgames.log build/testall/DOSGAMES.log 2>/dev/null
        printf '%-9s %s; %s\n' "$t" "$(grep -a 'finished:' build/testall/DOSGAMES.log | tail -1 | sed -E 's/^\[ *[0-9.]+\] //')" \
            "$(tail -1 build/testall/DOSGAMES.check)"
        continue ;;
    DOSTEST)
        sh apps/dostest/run_dostest.sh 150 >/dev/null 2>&1
        cp build/dostest.log build/testall/DOSTEST.log 2>/dev/null
        printf '%-9s %s\n' "$t" "$(grep -a 'finished:' build/testall/DOSTEST.log | tail -1 | sed -E 's/^\[ *[0-9.]+\] //')"
        continue ;;
    esac
    make -s image TESTCFG="$t.CFG $extra" >/dev/null 2>&1 || { printf '%-9s BUILD FAILED\n' "$t"; continue; }
    log=build/testall/$t.log
    rm -f $log
    if [ $t = NETTEST ]; then
        python3 apps/nettest/httpd.py 8000 >/dev/null 2>&1 & hp=$!
    fi
    wav=build/testall/$t.wav
    rm -f $wav
    if [ -n "$check" ]; then
        AUDIODEV=wav,path=$wav SERIAL=file:$log timeout $secs tools/run.sh -display none >/dev/null 2>&1
    else
        SERIAL=file:$log timeout $secs tools/run.sh -display none >/dev/null 2>&1
    fi
    [ -n "${hp:-}" ] && kill $hp 2>/dev/null && hp=""
    v=$(grep -a "$pat" $log | tail -1 | sed -E 's/^\[ *[0-9.]+\] //')
    p=$(grep -a -c "KERNEL PANIC" $log)
    [ "$p" != "0" ] && v="$v  *** KERNEL PANIC ***"
    if [ -n "$check" ]; then
        # the recording: pitch and timing of what the suite played
        python3 $check $wav $log > build/testall/$t.audio 2>&1
        v="$v; audio: $(tail -1 build/testall/$t.audio)"
        rm -f $wav
    fi
    printf '%-9s %s\n' "$t" "${v:-no verdict (see $log)}"
done
