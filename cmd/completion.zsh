#compdef kurac
_kurac() {
    local -a matches
    local sep=$'\x1f'
    local joined="${(pj:$sep:)words}"
    matches=("${(@f)$(kurac complete zsh $((CURRENT - 1)) "$joined" 2>/dev/null)}")
    ((${#matches} > 0)) && _describe -t completions 'kurac' matches
}
_kurac "$@"
