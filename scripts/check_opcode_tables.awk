# Compare the documented wire IDs with the VM declaration, dispatch and display tables.
# The format-v1 vectors independently verify the canonical JSON input.
function problem(message) {
    printf "%s:%d: %s\n", FILENAME, FNR, message > "/dev/stderr"
    failed = 1
}

FNR == 1 { table = ""; rows = 0 }

FILENAME == ARGV[1] && /"[A-Z][A-Z0-9_]*"[[:space:]]*:/ {
    split($0, fields, "\"")
    number = fields[3]
    gsub(/[^0-9]/, "", number)
    wire[number + 0] = fields[2]
    ++wire_count
}

FILENAME == ARGV[2] && /^typedef enum \{/ { table = "enum"; next }
FILENAME == ARGV[3] && / executors\[\] = \{/ { table = "dispatch"; next }
FILENAME == ARGV[4] && / descriptors\[\] = \{/ { table = "display"; next }

table && /^}/ {
    if (rows != wire_count)
        problem(table " must contain one row per published opcode")
    ++checked
    table = ""
}

table == "enum" {
    if ($0 !~ /^    [A-Z][A-Z0-9_]* = [0-9]+,[[:space:]]+\/\*\*< [^ *].* \*\/$/) {
        problem("give each opcode its wire ID and a short description on one line")
        next
    }
    id = $3 + 0
    if (!(id in wire) || id != rows)
        problem("unexpected wire ID for " $1)
    name = wire[id]
    if (name ~ /^(INCLUDE|IMPORT|MAIN|DIR)$/)
        name = "MODULE_" name
    if ($1 != name)
        problem("wire ID " id " belongs to " name)
    if (!rows)
        column = index($0, "/**<")
    if (index($0, "/**<") != column)
        problem("align the opcode descriptions in one column")
    opcodes[rows++] = $1
}

table == "dispatch" || table == "display" {
    if ($0 !~ /^    \[[A-Z][A-Z0-9_]*\] = /) {
        problem("use one explicitly indexed opcode entry per line")
        next
    }
    key = $1
    gsub(/[][]/, "", key)
    if (key != opcodes[rows])
        problem("expected [" opcodes[rows] "] in " table)
    if (table == "dispatch" && $0 !~ /^    \[[A-Z][A-Z0-9_]*\] = exec_[[:alnum:]_]+,$/)
        problem("name the handler on the opcode's own line")
    if (table == "display") {
        if ($0 !~ / = \{\.code = U"[A-Z][A-Z0-9_]*"(, [^{}]+)?\},$/)
            problem("keep the mnemonic and operand formats in one descriptor")
        split($0, fields, "\"")
        if (fields[2] != wire[rows])
            problem("expected the published mnemonic " wire[rows] " for " key)
    }
    ++rows
}

END {
    if (!wire_count || checked != 3)
        problem("missing opcode manifest, declaration, dispatch table or display table")
    exit failed
}
