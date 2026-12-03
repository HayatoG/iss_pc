"""DEVELOPMENT BUILDS ONLY. Never part of a release build (see build_launcher.py --release).
Opens the unvalidated approved artwork for a test profile that carries the marker file."""
import os
from pathlib import Path

MARKER = 'ENABLE-UNVALIDATED-APPROVED-PROMPTS.txt'


def allowed(user):
    profile = Path(user)
    # First Light keeps its profile in a sub-folder of the test profile.
    for folder in (profile, profile.parent):
        marker = folder / MARKER
        if marker.is_file() and os.environ.get('ISS_USER_DIR') and \
                Path(os.environ['ISS_USER_DIR']).resolve() == folder.resolve():
            print('*** EXPERIMENTAL: unvalidated approved button artwork ACTIVE for test profile '
                  + str(folder) + ' ***', flush=True)
            return True
    return False
