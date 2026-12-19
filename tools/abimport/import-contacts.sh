#!/bin/bash
# import-contacts.sh [--dry-run]: copies this Mac's Contacts into the PowerPC apps' address book (the one ppcx
# keeps in ~/Library/Application Support/Behistun/AddressBook), for the logged-in user. Run it in that user's
# session: macOS asks once for the Contacts permission. People already in the PowerPC book are skipped (same
# name, and an e-mail address in common when both have one), so it can be run again to bring in new contacts.
# Only counts are printed; the temporary vCard file is removed.
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT=${BEHISTUN_ROOT:-/Library/Behistun}
TMPD=$(mktemp -d "${TMPDIR:-/tmp}/bhcontacts.XXXXXX") || exit 1
chmod 700 "$TMPD"; trap 'rm -rf "$TMPD"' EXIT
"$HERE/abexport" "$TMPD/contacts.vcf" || exit $?
cd "$TMPD" && OAH_GTB=1 "$ROOT/behistun" "$HERE/abimport" "$TMPD/contacts.vcf" "$@" 2>/dev/null
