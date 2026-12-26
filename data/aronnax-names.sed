# Puts Aronnax's names into Nemo's documentation while building (sed -E), so the upstream
# files merge cleanly. The action file format keeps its name: "[Nemo Action]", "Nemo actions".

s|^Nemo is the file manager for the Cinnamon desktop\.|Aronnax is a file manager based on @FORMAT@, the file manager of the Cinnamon desktop.|
s|the Cinnamon File Manager|a file manager and file chooser|

s|github\.com/linuxmint/nemo/wiki|@WIKI@|g
s|https?://github\.com/linuxmint/nemo|https://github.com/hoxton314/aronnax|g
s|http://www\.gnome\.org/projects/nemo/|https://github.com/hoxton314/aronnax|g
s|@WIKI@|github.com/linuxmint/nemo/wiki|g

s|share/actions/nemo|share/aronnax/actions|g
s|org\.nemo\.|org.aronnax.|g

# Names of source files stay
s|libnemo-private/nemo-|@SOURCE@|g
s|\[Nemo Action\]|[@FORMAT@ Action]|g
s|Nemo([ -][Aa]ctions?)|@FORMAT@\1|g
/linuxmint\/nemo\/wiki/!s|\<nemo\>|aronnax|g
s|\<Nemo\>|Aronnax|g
s|@FORMAT@|Nemo|g
s|@SOURCE@|libnemo-private/nemo-|g
