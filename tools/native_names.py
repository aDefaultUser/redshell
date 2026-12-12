"""Readable labels for CodeWarrior function symbols in the native index."""

import re


_OPERATORS = {
    "__eq": "operator==",
    "__nw": "operator new",
    "__nwa": "operator new[]",
    "__dl": "operator delete",
    "__dla": "operator delete[]",
}


def display_name(name: str) -> str:
    """Recover the qualified function name without decoding its parameters."""
    # The exporter wraps the original symbol and appends the hook's address.
    hook = re.fullmatch(r"hook_(.+)_[0-9A-Fa-f]{8}", name)
    symbol = hook[1] if hook else name
    prefix = "hook_" if hook else ""
    method, separator, encoded = symbol.rpartition("__")
    if not separator:
        return prefix + symbol
    if not method.isascii() or not method.isidentifier() or "__" in method.lstrip("_"):
        return name

    # A single owner has just a length. Qn introduces n length-prefixed scopes.
    scopes = []
    if encoded.startswith("Q"):
        if not re.match(r"Q[2-9]", encoded):
            return name
        count = int(encoded[1])
        encoded = encoded[2:]
    else:
        count = 0 if encoded.startswith("F") else 1
    for _ in range(count):
        length = re.match(r"[1-9][0-9]*", encoded)
        if not length or length.end() > len(str(len(encoded))):
            return name
        end = length.end() + int(length[0])
        scope = encoded[length.end():end]
        if not scope.isascii() or not scope.isidentifier():
            return name
        scopes.append(scope)
        encoded = encoded[end:]

    # Check the function marker and first type code to avoid ordinary names like __FreeList.
    if not re.fullmatch(r"(?:C?V?|VC|S)F(?:v|[1-9ACFMPQRSTUVbcdefilswx][A-Za-z0-9_]*)", encoded):
        return name
    if method in ("__ct", "__defctor", "__dt"):
        if not scopes:
            return name
        method = ("~" if method == "__dt" else "") + scopes[-1]
    else:
        method = _OPERATORS.get(method, method)
    return prefix + "::".join([*scopes, method])
