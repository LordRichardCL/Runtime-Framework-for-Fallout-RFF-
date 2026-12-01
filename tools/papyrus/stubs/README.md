# Compile-time stubs for vanilla Fallout 4 scripts

Bethesda's script sources are not redistributable, so CI compiles RFF's Papyrus
against these minimal declarations instead. They declare only the types and
members RFF's scripts reference, with the vanilla signatures. They are **never
shipped**: `.pex` files call functions by name, so the game's real scripts are
what run in game.

If you have the Creation Kit, you can compile against the real `Scripts/Source/Base`
instead (or use the CK compiler); the output is equivalent.

`../Fallout4.flg` defines the user flags in Caprica's syntax, with the same bit
indices as the Creation Kit's `Institute_Papyrus_Flags.flg`. Caprica's flag files
do not support comments, so the notes live here.
