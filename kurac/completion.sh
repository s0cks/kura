_kurac() {
    local IFS=$'\n'
    local joined
    printf -v joined '%s\x1f' "${COMP_WORDS[@]}"
    COMPREPLY=($(kurac complete bash "$COMP_CWORD" "${joined%$'\x1f'}" 2>/dev/null))
}
complete -o filenames -F _kurac kurac
