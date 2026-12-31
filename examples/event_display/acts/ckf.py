"""Inspect track candidates from ACTS Fatras, digitization, seeding and CKF."""

import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

import acts
import acts.examples as ex
from acts import UnitConstants as u
from acts.examples import reconstruction as reco
from acts.examples import simulation as sim

import nodehammer_acts as nh


def export_detector(detector, destination, cli):
    """Export nominal sensitive planes with exact IDs and their ACTS bit layout."""
    with TemporaryDirectory() as directory:
        sensors = Path(directory) / "sensors.json"
        bare = Path(directory) / "sensors.nhb"
        ids = nh._writeSensors(
            detector.trackingGeometry(), detector.nominalGeometryContext(), sensors
        )
        subprocess.run([cli, "convert", "-i", sensors, "-o", bare], check=True)
        return nh._bindSensors(bare, ids, destination)


def run(args):
    if args.geometry == "odd":
        from acts.examples.odd import getOpenDataDetector

        detector = getOpenDataDetector(buildCalorimeter=False, buildMuonSystem=False)
    else:
        detector = ex.GenericDetector()
    geometry = detector.trackingGeometry()
    mapping = None
    if args.detector_source:
        mapping = nh.bindDD4hep(detector.trackingGeometry(), args.detector_source.read_bytes())
    elif args.detector:
        mapping = export_detector(detector, args.detector, args.cli)
    field = acts.ConstantBField(acts.Vector3(0, 0, 2 * u.T))
    config = args.acts / "Examples" / "Configs"
    sequence = ex.Sequencer(events=args.events, numThreads=1, logLevel=acts.logging.INFO)
    for decorator in detector.contextDecorators():
        sequence.addContextDecorator(decorator)

    random = ex.RandomNumbers(seed=407)
    sim.addParticleGun(
        sequence,
        sim.MomentumConfig(1 * u.GeV, 6 * u.GeV, transverse=True),
        sim.EtaConfig(-1.8, 1.8, uniform=True),
        sim.PhiConfig(-180 * u.degree, 180 * u.degree),
        sim.ParticleConfig(6, acts.PdgParticle.eMuon, randomizeCharge=True),
        rnd=random,
    )
    sim.addFatras(sequence, geometry, field, rnd=random)
    sim.addDigitization(
        sequence,
        geometry,
        field,
        digiConfigFile=config / f"{args.geometry}-digi-smearing-config.json",
        rnd=random,
    )
    sim.addDigiParticleSelection(sequence, sim.ParticleSelectorConfig(measurements=(7, None)))
    reco.addSeeding(
        sequence,
        geometry,
        field,
        geoSelectionConfigFile=config / f"{args.geometry}-seeding-config.json",
        seedFinderConfigArg=reco.SeedFinderConfigArg(
            r=(None, 200 * u.mm),
            deltaR=(1 * u.mm, 300 * u.mm),
            z=(-2000 * u.mm, 2000 * u.mm),
            collisionRegion=(-250 * u.mm, 250 * u.mm),
            maxSeedsPerSpM=1,
            minPt=500 * u.MeV,
            impactMax=3 * u.mm,
        ),
        seedFinderOptionsArg=reco.SeedFinderOptionsArg(bFieldInZ=2 * u.T),
    )
    reco.addCKFTracks(
        sequence,
        geometry,
        field,
        reco.TrackSelectorConfig(nMeasurementsMin=7),
        reco.CkfConfig(
            chi2CutOffMeasurement=15,
            chi2CutOffOutlier=25,
            numMeasurementsCutOff=10,
            seedDeduplication=True,
            stayOnSeed=True,
        ),
    )
    if args.stage == "ambi":
        reco.addAmbiguityResolution(sequence, tracks="ckf_tracks")
    with nh.addEventWriter(
        sequence,
        inputTracks=f"{args.stage}_tracks",
        inputMeasurements="measurements",
        stage=args.stage,
        recording=args.recording,
        port=args.port,
        detector=mapping,
    ):
        sequence.run()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--acts", type=Path, required=True, help="ACTS source directory")
    parser.add_argument("--geometry", choices=("generic", "odd"), default="generic")
    parser.add_argument("--stage", choices=("ckf", "ambi"), default="ckf")
    parser.add_argument("--events", type=int, default=3)
    parser.add_argument("--recording", type=Path, default=Path("ckf.nhe"))
    parser.add_argument("--port", type=int, default=0, help="Local live viewer port")
    geometry = parser.add_mutually_exclusive_group()
    geometry.add_argument(
        "--detector-source", type=Path, help="Match ODD surfaces to an existing DD4hep NHB"
    )
    geometry.add_argument("--detector", type=Path, help="Also write a matching sensor NHB")
    parser.add_argument("--cli", default="nodehammer", help="CLI for --detector export")
    options = parser.parse_args()
    if not 0 <= options.port <= 65535:
        parser.error("--port must be in 0..65535")
    if options.events < 1:
        parser.error("--events must be positive")
    if options.detector_source:
        if options.geometry != "odd" or not hasattr(nh, "bindDD4hep"):
            parser.error("--detector-source requires --geometry odd and the ACTS DD4hep plugin")
        if options.detector_source.resolve() == options.recording.resolve():
            parser.error("Choose different paths for --detector-source and --recording")
    if options.detector and options.detector.resolve() == options.recording.resolve():
        parser.error("Choose different paths for --detector and --recording")
    run(options)
