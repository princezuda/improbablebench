; Macros for the DOS VM test programs; include right after "org 100h".

%macro PRINT 1
        mov dx, %1
        call print
%endmacro

%macro DEBUG 1
        mov si, %1
        call e9str
%endmacro
