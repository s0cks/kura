complete -c kurac -f -a '(set -l w (commandline -opc) (commandline -ct); kurac complete fish (count (commandline -opc)) (string join \x1f $w) 2>/dev/null)'
