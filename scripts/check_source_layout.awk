# Check file documentation and the layout of named records in implementation tables.
# The Unicode and schema generators own the banners in their output.
function problem(path, line, message) {
    printf "%s:%d: %s\n", path, line, message > "/dev/stderr"
    failed = 1
}

function check_header(path,    line, n, name, base, brief, closed) {
    base = path
    sub(/^.*\//, "", base)
    while ((getline line < path) > 0) {
        ++n
        if (n == 1 && line !~ /^\/\*\*/) {
            problem(path, n, "start with a Doxygen file description")
            break
        }
        if (line ~ /@file[[:space:]]/) {
            name = line
            sub(/^.*@file[[:space:]]+/, "", name)
            sub(/[[:space:]].*$/, "", name)
        }
        if (line ~ /@brief[[:space:]]+[^[:space:]*]/)
            brief = 1
        if (brief && line ~ /#[0-9]+|(^|[^[:alnum:]_])(GC|BA|AC)-[0-9]+/)
            problem(path, n, "describe the file's purpose without an issue or checklist number")
        if (line ~ /\*\//) {
            closed = 1
            break
        }
    }
    close(path)
    if (name != base && name != path)
        problem(path, 1, "@file must name this file")
    if (!brief || !closed)
        problem(path, 1, "include a @brief description in the opening file comment")
}

# Match adjacent flat registration records. Mask string contents so punctuation
# in a literal cannot look like a second row. Numeric vectors can share a line.
function check_table_rows(path,    line, n) {
    while ((getline line < path) > 0) {
        ++n
        gsub(/"([^"\\]|\\.)*"/, "\"\"", line)
        sub(/^.*\[\][[:space:]]*=[[:space:]]*\{[[:space:]]*/, "", line)
        if (line ~ /^[[:space:]]*\{[^{}]*\},[[:space:]]*\{[^{}]*\}/ &&
            line ~ /^[[:space:]]*\{[[:space:]]*([.&"]|[A-Z][A-Z_0-9]*,[[:space:]]*")/)
            problem(path, n, "put each named table entry on its own line")
    }
    close(path)
}

BEGIN {
    for (i = 1; i < ARGC; i++) {
        path = ARGV[i]
        if (path == "lib/strings/unicode_data.h" || path == "src/module/module_json_schema.h")
            continue
        check_header(path)
        if (path !~ /^test\//)
            check_table_rows(path)
    }
    exit failed
}
