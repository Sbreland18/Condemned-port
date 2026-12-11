//! The files of Condemned (title 534507D2, version 0.0.0.2, the one retail release), as the
//! owner's dump holds them: path inside the game partition, size and SHA-256. Facts only, as in
//! docs/phase0.md; no game data. Made from the extracted files with a SHA-256 of each.

pub struct DumpFile {
    pub path: &'static str,
    pub size: u64,
    pub sha256: &'static str,
}

/// default.xex, the quick check.
pub const XEX: &str = "default.xex";

pub const FILES: [DumpFile; 27] = [
    DumpFile { path: "Layer0.Arch00", size: 1452989910, sha256: "B9BF16DFE7F0521C96083CF71E3251AA54188618738D744912D424911719EAC4" },
    DumpFile { path: "Layer1.Arch00", size: 1376372846, sha256: "46D8AE5C6EA0909CED103DE700FEA867275C9CFD929E19E134D58A0C8496CA10" },
    DumpFile { path: "autoexec.cfg", size: 764, sha256: "013D2BF18B9E1EB2B09283126826D83B8A6359BEA614785F94D0C44FCA605BA2" },
    DumpFile { path: "default.archcfg", size: 36, sha256: "F9EE033661302D847375BD7428AECBE0767FEEFF8E0055480B93C10C50B580D2" },
    DumpFile { path: "default.xex", size: 19841024, sha256: "9D2DBD7A709B68F587E59564819315F3955585B91A533DDAE241CC832DA59FCF" },
    DumpFile { path: "StartupAssets/AttractVideo.wmv", size: 51053996, sha256: "E68BC3F7AE48DE917A9893B6B795D009E7B90DF22AB84EF9CDB7AFC96C87C065" },
    DumpFile { path: "StartupAssets/BadgeBronze.wmv", size: 19197780, sha256: "42B131D2BC09C4B252AC498DE09B64E1CEECA2D9A42F95CAF06344ADC294162F" },
    DumpFile { path: "StartupAssets/BadgeSilver.wmv", size: 24709954, sha256: "F95569B40F91E1011C84B97750F0B59E6FE9DE0FE16A4FE462B719DED85D29E8" },
    DumpFile { path: "StartupAssets/BadgeSilverAudio.wmv", size: 3141768, sha256: "D70163CB955EF9AD5A553D046081E1FDC181EE915B47665B56EB61E9F276E53F" },
    DumpFile { path: "StartupAssets/BirdBath.wmv", size: 2525250, sha256: "B16FF9289106EEB8E5D0851561AFFBCFF978BAD20B6DD8927EDEF51D210ABD5A" },
    DumpFile { path: "StartupAssets/ESRBNotice.jpg", size: 30076, sha256: "13F1ADC8574625DCF590F59DC048AB7DACB57A8ECFD5D992F24F64ACB2F0E01B" },
    DumpFile { path: "StartupAssets/FinalCreds.wmv", size: 96910668, sha256: "4767BF14316F37878790B90C8950AA0FAA30A59978628950FC334E96A0CD0FB1" },
    DumpFile { path: "StartupAssets/MellMasterGold.wmv", size: 99158506, sha256: "581B95E3D3883FECA0180FC8BF5F6F4390F3704CCAB6C93D4AD4772DF4ABC1BF" },
    DumpFile { path: "StartupAssets/MonoLithBumper.wmv", size: 1869648, sha256: "EB51BBF340819DD895DFFDB2D267F1C27E649093302BAB18D8C284431B2A4CDC" },
    DumpFile { path: "StartupAssets/Revenge.wmv", size: 19725786, sha256: "A6A00F4F85B869FD569F54FA078322D9915449FEB22302FA350BD2E474B4A3A1" },
    DumpFile { path: "StartupAssets/StaticTV.wmv", size: 36629942, sha256: "63088EA9B60731DC4028FE27DE10B00BCA5CD9A509181EDC3F75EB70913A15E2" },
    DumpFile { path: "StartupAssets/Stickfighter.wmv", size: 65038200, sha256: "E82BFA625276E81FE2B0F2C7A90E779B9189A9A1FDFD8BC226CE114EC32075D5" },
    DumpFile { path: "StartupAssets/TheDark_4-5-04.wmv", size: 266283419, sha256: "F6F260251517DD2F04133E318A958886070B74D08599F0CB5272875ABBFAA2BF" },
    DumpFile { path: "StartupAssets/birdbathTV.wmv", size: 3125672, sha256: "B1CBF2EDD15C8CEF5CF57B7968C84108F7D5DAB05F815466B9E3B8D0BE69C528" },
    DumpFile { path: "StartupAssets/compassion.wmv", size: 24325960, sha256: "CFD9129924C019B28C332CE0A5E1778531D13B5E41B39AB4DBF90EBB5E33D8C0" },
    DumpFile { path: "StartupAssets/jawrip.wmv", size: 18773774, sha256: "E126089C244F79FD9E666DA92968CA5CB7938A1369251CCF07DD7DE2E76AD7AC" },
    DumpFile { path: "StartupAssets/meleemasterbronze.wmv", size: 2397642, sha256: "A3BA217DB8BF31810664BAA376E1D79773BDC8D00F17B227FE2F83F59060FE53" },
    DumpFile { path: "StartupAssets/meleemastersilver.wmv", size: 2181678, sha256: "36AE2EFE4F91DECE9D57D9233206EC6ECE9C76BF5BE30C5FE2A4AA28E4A54F59" },
    DumpFile { path: "StartupAssets/meleemayhem.wmv", size: 19162085, sha256: "6F605908397FB9BD4F06F044CE2889C995742A1AECD196DE3962A812BC9C953A" },
    DumpFile { path: "StartupAssets/revenge2.wmv", size: 24837984, sha256: "29F71483A18666E4BB1DFE0FA4F83DE074E20CFF874605801DF6931008CCDFFF" },
    DumpFile { path: "StartupAssets/segalogo.wmv", size: 517636, sha256: "10C0C96D2A70439010F26CAB30EC35B14DE30EF3EE967CD0C7A4AA4D42FB1A29" },
    DumpFile { path: "StartupAssets/wblogo.wmv", size: 2997672, sha256: "F45E25DAE96CDD866FDAD9F5CE67075D4BB73BC3A9A9FEB02C36B7D9F71AB1AB" },
];

pub fn total_size() -> u64 {
    FILES.iter().map(|f| f.size).sum()
}
