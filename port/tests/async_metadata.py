# SPDX-License-Identifier: GPL-2.0-or-later
"""Wait for an observable metadata publication, not an arbitrary test sleep."""
import time
from PySide6.QtCore import QCoreApplication
_APP=None

def wait_metadata(case, backend, timeout=3):
    global _APP
    _APP=QCoreApplication.instance() or QCoreApplication([])
    deadline=time.monotonic()+timeout
    while time.monotonic()<deadline:
        _APP.processEvents()
        discovery=backend.saves._discovery
        if not backend._metadata_pending and not discovery.busy and discovery.pending is None and not discovery.scheduled:
            case.assertFalse(backend._metadata_error, 'metadata failed instead of publishing')
            return
        time.sleep(.001)
    case.fail('metadata did not publish before the bounded deadline')
