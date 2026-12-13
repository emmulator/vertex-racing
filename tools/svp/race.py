"""Shared input schedule: boot -> menus -> Beginner race, then gas held with periodic steering.
Import after setting os.environ['CORE'] / ['ROM'] (lr.py reads them). Deterministic: same frames every run.
    from race import start_race, race_frame
    start_race(); for k in range(600): race_frame(k)     # one 60 Hz frame per call
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lr import *
def start_race():
    run(700)
    for i in range(10): run(55); run(5, held=[START])
    run(400); run(120, held=[B])
def race_frame(k):
    held = [B] + ([LEFT] if (k // 150) % 4 == 1 else [RIGHT] if (k // 150) % 4 == 3 else [])
    run(1, held=held)
