# The Win32 side (system DLLs and applications) is built by tools/w32build.py,
# which knows the DLL bases, import graph and application manifests.
win32:
	@true
apps:
	@true
stage-win32:
	$(PY) tools/w32build.py
