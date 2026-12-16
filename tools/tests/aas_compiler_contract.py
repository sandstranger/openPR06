#!/usr/bin/env python3
"""Guard the in-engine Quake 4 AAS navigation compiler and its dmap wiring."""

from __future__ import annotations

import re
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
TEST_PATH = "tools/tests/aas_compiler_contract.py"

COMPILER_SOURCES = (
    "src/tools/compilers/aas/AASBuild.cpp",
    "src/tools/compilers/aas/AASBuild_file.cpp",
    "src/tools/compilers/aas/AASBuild_gravity.cpp",
    "src/tools/compilers/aas/AASBuild_ledge.cpp",
    "src/tools/compilers/aas/AASBuild_local.h",
    "src/tools/compilers/aas/AASBuild_merge.cpp",
    "src/tools/compilers/aas/AASBuild_tactical.cpp",
    "src/tools/compilers/aas/AASCluster.cpp",
    "src/tools/compilers/aas/AASCluster.h",
    "src/tools/compilers/aas/AASReach.cpp",
    "src/tools/compilers/aas/AASReach.h",
    "src/tools/compilers/aas/Brush.cpp",
    "src/tools/compilers/aas/Brush.h",
    "src/tools/compilers/aas/BrushBSP.cpp",
    "src/tools/compilers/aas/BrushBSP.h",
)


def read(relative_path: str) -> str:
    return (ROOT / relative_path).read_bytes().decode("windows-1252")


def function_body(source: str, signature: str, context: str) -> str:
    start = source.find(signature)
    if start < 0:
        raise AssertionError(f"Missing {signature!r} in {context}")
    opening = source.find("{", start + len(signature))
    if opening < 0:
        raise AssertionError(f"Missing body for {signature!r} in {context}")

    depth = 0
    for index in range(opening, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[opening + 1 : index]
    raise AssertionError(f"Unterminated body for {signature!r} in {context}")


def require(source: str, token: str, context: str) -> None:
    if token not in source:
        raise AssertionError(f"Missing {token!r} in {context}")


def forbid(source: str, token: str, context: str) -> None:
    if token in source:
        raise AssertionError(f"Unexpected {token!r} in {context}")


def validate_compiler_sources_present() -> None:
    for relative_path in COMPILER_SOURCES:
        path = ROOT / relative_path
        if not path.is_file():
            raise AssertionError(f"Missing AAS compiler source {relative_path}")

    sources = read("tools/build/meson_sources.py")
    require(sources, '"tools/compilers/aas/*.cpp",', "engine source globs")


def validate_map_fidelity() -> None:
    build = read("src/tools/compilers/aas/AASBuild.cpp")

    # Quake 4 keeps func_group entities in the editable .map; the navigation mesh
    # has to see the same world brushes dmap and the runtime map loader do.
    require(build, "mapFile->Resolve();", "AAS map loading")

    # The Quake 4 .proc header carries a quoted version and the geometry CRC
    # between the file id and the first section.
    proc = function_body(
        build,
        "bool idAASBuild::LoadProcBSP( const char *name, unsigned int minFileTime )",
        "AAS .proc loader",
    )
    require(proc, "PROC_FILE_ID", "AAS .proc loader")
    require(proc, "is missing version", "AAS .proc loader")
    require(proc, "has no map file CRC", "AAS .proc loader")


def validate_dummy_file_behavior() -> None:
    build = read("src/tools/compilers/aas/AASBuild.cpp")

    # A map with nothing that uses an AAS type still needs a placeholder file, or
    # idAASLocal::Init() reports missing navigation on every load instead of
    # recognising a dummy through idAASFile::IsDummyFile().
    require(
        build,
        "bool idAASBuild::WriteDummyFile( const idStr &fileName, unsigned int mapFileCRC )",
        "AAS dummy writer",
    )
    body = function_body(
        build,
        "bool idAASBuild::Build( const idStr &fileName, const idAASSettings *settings )",
        "AAS build",
    )
    require(body, "WriteDummyFile( fileName, mapFile->GetGeometryCRC() );", "AAS build")

    optimize = function_body(
        read("src/aas/AASFile_optimize.cpp"),
        "void idAASFileLocal::Optimize( void )",
        "AAS optimizer",
    )
    # SetNum() leaves the dummy elements uninitialised; without these the compiler
    # writes raw allocator contents as edge 0 and face 0.
    require(optimize, "memset( &newEdges[0], 0, sizeof( newEdges[0] ) );", "AAS optimizer")
    require(optimize, "memset( &newFaces[0], 0, sizeof( newFaces[0] ) );", "AAS optimizer")


def validate_command_wiring() -> None:
    public = read("src/tools/compilers/compiler_public.h")
    require(public, "bool RunAASForMap( const idStr &mapName, const idCmdArgs *optionArgs );", "compiler_public.h")

    build = read("src/tools/compilers/aas/AASBuild.cpp")
    require(build, "bool RunAASForMap( const idStr &mapName, const idCmdArgs *optionArgs ) {", "AAS command core")
    # dmap must be able to compile navigation without a loaded game module.
    require(build, 'declManager->FindType( DECL_ENTITYDEF, "aas_types", false )', "AAS type discovery")
    forbid(build, "gameEdit->FindEntityDefDict", "AAS type discovery")

    common = read("src/framework/Common.cpp")
    dmap_registration = common.find('cmdSystem->AddCommand("dmap", Dmap_f,')
    if dmap_registration < 0:
        raise AssertionError("Missing dmap command registration in Common.cpp")
    tools_only = common.find("#ifdef ID_ALLOW_TOOLS", dmap_registration)
    if tools_only < 0:
        raise AssertionError("Expected an ID_ALLOW_TOOLS block after the dmap registration")

    # Map authors get the AAS compiler from any build that has dmap, not only
    # from an ID_ALLOW_TOOLS editor build.
    for command in ("runAAS", "runAASDir", "runReach", "runAASTactical"):
        registration = common.find(f'cmdSystem->AddCommand( "{command}", ')
        if registration < 0:
            raise AssertionError(f"Missing {command} command registration in Common.cpp")
        if not dmap_registration < registration < tools_only:
            raise AssertionError(f"{command} must register with dmap, outside ID_ALLOW_TOOLS")


def validate_dmap_runs_aas() -> None:
    dmap = read("src/tools/compilers/dmap/dmap.cpp")
    require(dmap, "RunAASForMap( passedName, &args )", "dmap AAS pass")
    forbid(dmap, "AAS compilation is not available", "dmap AAS pass")


def validate_output_paths_are_reported() -> None:
    # dmap writes beside the engine rather than beside the .map it read, so every
    # compiled output has to name the file it actually produced.
    require(read("src/tools/compilers/dmap/output.cpp"), "procFile->GetFullPath()", ".proc writer")
    require(read("src/cm/CollisionModel_files.cpp"), "fp->GetFullPath()", ".cm writer")
    require(read("src/aas/AASFile.cpp"), "aasFile->GetFullPath()", "AAS writer")


def validate_tactical_features() -> None:
    build = read("src/tools/compilers/aas/AASBuild.cpp")
    body = function_body(
        build,
        "bool idAASBuild::Build( const idStr &fileName, const idAASSettings *settings )",
        "AAS build",
    )
    # Quake 4 places features on the finished, optimized navigation and only for
    # the types whose settings ask for them (aas32).
    optimize = body.find("file->Optimize();")
    generate = body.find("AAS_GenerateTacticalFeatures( file, mapFile );")
    write = body.find("file->Write( name, mapFile->GetGeometryCRC() );")
    if not 0 <= optimize < generate < write:
        raise AssertionError("AAS build must generate tactical features after Optimize() and before Write()")
    require(body, "if ( aasSettings->generateTacticalFeatures ) {", "AAS build")
    tactical_rebuild = function_body(
        build, "bool idAASBuild::BuildTactical( const idStr &fileName, const idAASSettings *settings )", "AAS tactical rebuild"
    )
    # The file is loaded without a CRC check, which records none; it must be
    # written with the map's geometry CRC or the game rejects it as out of date.
    require(tactical_rebuild, "file->Write( name, mapFile->GetGeometryCRC() );", "AAS tactical rebuild")
    require(read("src/tools/compilers/compiler_public.h"), "void RunAASTactical_f( const idCmdArgs &args );", "compiler_public.h")

    tactical = read("src/tools/compilers/aas/AASBuild_tactical.cpp")
    for token in (
        "int AAS_GenerateTacticalFeatures( idAASFileLocal *file, const idMapFile *mapFile )",
        "collisionModelManager->FreeMap( mapFile->GetName() );",
        "CONTENTS_NOTACTICALFEATURES",
        "info_tactical_feature",
        "file->ClearTactical();",
    ):
        require(tactical, token, "AAS tactical generator")
    # Retail's 1024-bucket area hash listed features under unrelated areas; each
    # area must list only its own.
    forbid(tactical, "idHashIndex", "AAS tactical generator")

    aas = read("src/aas/AASFile.cpp")
    # openPR06: builds define HUMANHEAD, whose writer keeps Prey's 1.07 area record
    # (no per-area feature span); keep only that branch so the brace scan sees one record.
    aas = re.sub(r"#ifdef HUMANHEAD\r?\n(.*?)#else\r?\n.*?#endif\r?\n", r"\1", aas, flags=re.S)
    writer = function_body(aas, "bool idAASFileLocal::Write( const idStr &fileName, unsigned int mapFileCRC )", "AAS writer")
    require(writer, "areas[i].cluster, areas[i].clusterAreaNum, num );", "AAS writer")
    require(writer, r'aasFile->WriteFloatString( "featureIndex %d {\n", featureIndexes.Num() );', "AAS writer")
    require(writer, r'aasFile->WriteFloatString( "features %d {\n", features.Num() );', "AAS writer")
    loader = function_body(aas, "bool idAASFileLocal::Load( const idStr &fileName, unsigned int mapFileCRC )", "AAS loader")
    require(loader, "if ( !ParseFeatureIndex( src ) ) { return false; }", "AAS loader")
    require(loader, "if ( !ParseFeatures( src ) ) { return false; }", "AAS loader")
    require(loader, "ValidateTactical();", "AAS loader")
    validate = function_body(aas, "void idAASFileLocal::ValidateTactical( void )", "AAS tactical validation")
    require(validate, "ClearTactical();", "AAS tactical validation")


RETAIL_CONTENTS_PAIRS = (
    # Quake 4 1.4.2's name table has an extra "solid" after "largeShotClip", so
    # every later name decodes to the flag one slot on; shipped .cm files were
    # written and are read through these pairs.
    ("solid", "CONTENTS_SOLID"),
    ("opaque", "CONTENTS_OPAQUE | CONTENTS_SIGHTCLIP"),
    ("water", "CONTENTS_WATER"),
    ("playerclip", "CONTENTS_PLAYERCLIP"),
    ("monsterclip", "CONTENTS_MONSTERCLIP"),
    ("moveableclip", "CONTENTS_MOVEABLECLIP"),
    ("ikclip", "CONTENTS_IKCLIP"),
    ("blood", "CONTENTS_BLOOD"),
    ("body", "CONTENTS_BODY"),
    ("corpse", "CONTENTS_CORPSE"),
    ("trigger", "CONTENTS_TRIGGER"),
    ("aas_solid", "CONTENTS_AAS_SOLID"),
    ("aas_obstacle", "CONTENTS_AAS_OBSTACLE"),
    ("flashlight_trigger", "CONTENTS_FLASHLIGHT_TRIGGER"),
    ("sightClip", "CONTENTS_SIGHTCLIP"),
    ("largeShotClip", "CONTENTS_LARGESHOTCLIP"),
    ("notacticalfeatures", "CONTENTS_VEHICLECLIP"),
    ("vehicleclip", "CONTENTS_FLYCLIP"),
    ("flyclip", "CONTENTS_PROJECTILE"),
    ("shotClip", "CONTENTS_ITEMCLIP"),
    ("itemclip", "0"),
)


def validate_collision_contents_names() -> None:
    import re

    debug = read("src/cm/CollisionModel_debug.cpp")
    start = debug.find("cm_retailContents[] = {")
    if start < 0:
        raise AssertionError("Missing the retail .cm contents pairing")
    table = debug[start : debug.find("};", start)]
    pairs = tuple(
        (name, flags.strip())
        for name, flags in re.findall(r'\{\s*"([^"]+)",\s*([^}]+?)\s*\}', table)
    )
    if pairs != RETAIL_CONTENTS_PAIRS:
        raise AssertionError(f"Retail .cm contents pairing changed: {pairs}")

    files = read("src/cm/CollisionModel_files.cpp")
    require(files, '#define CM_FILEVERSION\t\t"1.00"', "collision file version")  # openPR06: Prey's retail .cm version
    loader = function_body(
        files,
        "bool idCollisionModelManagerLocal::LoadCollisionModelFile( const char *name, unsigned int mapFileCRC )",
        "collision file loader",
    )
    # Quake 4's own versions ("2", "3") use the shifted pairing; Prey's "1.00" does not.
    require(loader, "const bool retailContentsNames = ( token != CM_FILEVERSION );", "collision file loader")
    require(files, "b->contents = ContentsFromString( token, retailContentsNames );", "collision brush parser")
    # Caches decoded the old way must not be reused.
    require(files, "CM_GENERATED_CACHE_PAYLOAD_VERSION = 2;", "generated collision cache")


def validate_merge_tree_integrity() -> None:
    bsp = read("src/tools/compilers/aas/BrushBSP.cpp")

    # A cell thinner than idWinding::IsTiny keeps loses its side portals, so a
    # separating winding clipped only by the node's portals ran to the edge of
    # the world: splits succeeded whether or not the plane crossed the cell and
    # left leaves whose portals lay outside their place in the tree.
    split = function_body(bsp, "bool idBrushBSPNode::Split( const idPlane &splitPlane, int splitPlaneNum )", "leaf split")
    ancestors = split.find("for ( idBrushBSPNode *n = parent; n && mid; child = n, n = n->parent ) {")
    if ancestors < 0 or ancestors > split.find("if ( !mid ) {"):
        raise AssertionError("idBrushBSPNode::Split must clip the separating winding by the planes above the node before using it")
    require(split, "mid = mid->Clip( n->plane, 0.1f, false );", "leaf split")
    require(split, "mid = mid->Clip( -n->plane, 0.1f, false );", "leaf split")

    constructor = function_body(bsp, "idBrushBSPNode::idBrushBSPNode( void )", "BSP node constructor")
    require(constructor, "parent = NULL;", "BSP node constructor")
    require(constructor, "mergedInto = NULL;", "BSP node constructor")

    # TryMergeLeafNodes finds references to the merged-away node through portal
    # bounds; a reference it misses must lead to the surviving node, never to
    # freed memory (Horde aasEnsure on q4dm7/q4dm8/q4dm10 crashed in
    # RemoveFlagRecurse with heap corruption).
    merge = function_body(bsp, "bool idBrushBSP::TryMergeLeafNodes( idBrushBSPPortal *portal, int side )", "leaf merge")
    forbid(merge, "delete node2;", "leaf merge")
    require(merge, "node2->mergedInto = node1;", "leaf merge")
    require(merge, "mergedLeafNodes.Append( node2 );", "leaf merge")
    redirect = function_body(
        bsp, "void idBrushBSP::RedirectMergedLeafNodes_r( idBrushBSPNode *node, int &numRedirected )", "merge redirect"
    )
    require(redirect, "while ( leafNode->mergedInto ) {", "merge redirect")
    finish = function_body(bsp, "int idBrushBSP::FinishLeafNodeMerges( void )", "merge finish")
    if not 0 <= finish.find("RedirectMergedLeafNodes_r( root, numRedirected );") < finish.find("mergedLeafNodes.DeleteContents( true );"):
        raise AssertionError("FinishLeafNodeMerges must repoint the tree before freeing merged nodes")
    destructor = function_body(bsp, "idBrushBSP::~idBrushBSP( void )", "BSP destructor")
    if not 0 <= destructor.find("FinishLeafNodeMerges();") < destructor.find("RemoveMultipleLeafNodeReferences_r( root );"):
        raise AssertionError("idBrushBSP must finish pending merges before freeing the tree")

    caller = function_body(
        read("src/tools/compilers/aas/AASBuild_merge.cpp"), "void idAASBuild::MergeLeafNodes( idBrushBSP &bsp )", "AAS merge"
    )
    walk = caller.find("MergeLeafNodes_r( bsp, bsp.GetRootNode() );")
    finish_call = caller.find("bsp.FinishLeafNodeMerges();")
    first_tree_use = caller.find("RemoveFlagRecurse( NODE_DONE );")
    if not 0 <= walk < finish_call < first_tree_use:
        raise AssertionError("idAASBuild::MergeLeafNodes must finish the merges before walking the tree again")
    require(caller, "were missed by the merge", "AAS merge")


def validate_cluster_flood_order() -> None:
    cluster = read("src/tools/compilers/aas/AASCluster.cpp")

    # The flood appends each portal to file->portalIndex when it first reaches
    # it, which orders every cluster's portals and their clusterAreaNum in the
    # .aas file and decides which portal a third cluster demotes. A stack that
    # pops its last entry and reverses each area's neighbors keeps the order of
    # the original recursion without its depth; a FIFO queue does not.
    flood = function_body(
        cluster,
        "bool idAASCluster::FloodClusterAreas_r( int startAreaNum, int clusterNum, idList<int> &clusterAreas )",
        "cluster flood",
    )
    forbid(flood, "FloodClusterAreas_r(", "cluster flood")
    require(flood, "const int areaNum = stack[stack.Num() - 1];", "cluster flood")
    require(flood, "stack.RemoveIndex( stack.Num() - 1 );", "cluster flood")
    # Reverse only the neighbors of the area just flooded, after all of them are pushed.
    first_neighbor = flood.find("const int firstNeighbor = stack.Num();")
    if not 0 <= flood.find("clusterAreas.Append( areaNum );") < first_neighbor < flood.find("stack.Append( otherArea );"):
        raise AssertionError("The cluster flood must note where an area's neighbors start before pushing them")
    reverse = flood.find("for ( int low = firstNeighbor, high = stack.Num() - 1; low < high; low++, high-- ) {")
    if not 0 <= flood.find("reach = reach->rev_next") < reverse < flood.find("idSwap( stack[low], stack[high] );"):
        raise AssertionError("The cluster flood must reverse an area's neighbors after collecting all of them")

    # Area clusterAreaNum follows ascending area numbers, as the original scan did.
    find = function_body(cluster, "bool idAASCluster::FindClusters( void )", "cluster search")
    if not 0 <= find.find("clusterAreas.Sort();") < find.find("NumberClusterAreas( clusterNum, clusterAreas );"):
        raise AssertionError("FindClusters must sort a cluster's areas before numbering them")


def validate_ci_wiring() -> None:
    validator = read("tools/validation/openq4_validate.py")
    if validator.count("aas_compiler_contract.py") != 1:
        raise AssertionError("Local validation must register the AAS compiler contract exactly once")

    # openPR06: no push-verification/commit-validation workflows; openq4_validate.py is the runner.


def main() -> None:
    validate_compiler_sources_present()
    validate_map_fidelity()
    validate_dummy_file_behavior()
    validate_command_wiring()
    validate_dmap_runs_aas()
    validate_output_paths_are_reported()
    validate_tactical_features()
    validate_collision_contents_names()
    validate_merge_tree_integrity()
    validate_cluster_flood_order()
    validate_ci_wiring()
    print("aas_compiler_contract: ok")


if __name__ == "__main__":
    main()
