# What R8 may not leave out, besides what the manifest and the libraries' own rules name.

# The game's native code finds these by name: methods by GetMethodID, native ones by their Java_ names.
-keep class dev.nfs3hp.port.NFS3Activity { *; }
-keep class org.libsdl.app.** { *; }

# The names stay.  A Java crash still has to go through retrace with the build's own map (tools/keep_symbols.py):
# R8 moves methods from class to class, and the numbers in the trace are not the source's lines.
-dontobfuscate
