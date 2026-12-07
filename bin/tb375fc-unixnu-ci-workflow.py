#!/usr/bin/env python3
"""TB375FC change to UniXNU .github/workflows/macos.yml (idempotent): after a successful kernel step,
upload the kernel output as a short-lived artifact -- only when the repository is private.

Upstream uploads text logs only, because kernels/kernelcaches derive from Apple software. The TB375FC
build repository (billyham07, private) needs the kernel back on wo4; a private artifact readable by
the owner only is the same as building on the owner's own Mac. The `private` guard keeps the step
inert anywhere public.

  python3 bin/tb375fc-unixnu-ci-workflow.py work/uefi/UniXNU
"""
import sys
from pathlib import Path

p = Path(sys.argv[1]) / '.github/workflows/macos.yml'
s = p.read_text()
if 'tb375fc-kernel-' in s:
    print('already patched')
    sys.exit()
anchor = '        run: ./unixnu build kernel\n'
if s.count(anchor) != 1:
    sys.exit('build kernel step not found as expected')
add = anchor + '''
      # TB375FC private build repository only: hand the kernel output back to the owner's build host.
      # It contains prelinked Apple kexts, so this step must never run in a public repository.
      - name: Upload the kernel output (private repository only)
        if: steps.kernel.outcome == 'success' && github.event.repository.private
        uses: actions/upload-artifact@cf430e030ddbb5b0abf93d22962f4752f3646cd9 # v7.0.2
        with:
          name: tb375fc-kernel-${{ github.run_id }}-${{ github.run_attempt }}
          path: ${{ steps.check.outputs.work }}/kernel/
          if-no-files-found: error
          retention-days: 3
'''
p.write_text(s.replace(anchor, add))
print('patched', p)
