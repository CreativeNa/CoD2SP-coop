# Build the probe mod for the TEST COPY only.
#
# How the hook works: the engine calls maps/<level>.gsc::main(). We take the original
# script from the game's own iwd, rename its main() to coop_orig_main(), and prepend a
# wrapper that starts a monitor thread and then calls the original. Mission logic is
# therefore untouched and executed exactly as before; our code only observes.
#
# Output: <test install>\mods\coop\z_coop.iwd  (zip with maps/moscow.gsc)
# Launch: CoD2SP_s.exe +set fs_game mods/coop +set logfile 2 +set developer 1 +map moscow

param(
    [string]$GameDir = "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2",
    [string]$TestDir = "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2 - coop-test",
    [string]$Level = "moscow",
    [ValidateSet('probe', 'puppet', 'follow', 'char', 'net', 'net2', 'net3', 'net4', 'net5', 'net6', 'net7')]
    [string]$Probe = 'puppet',
    [string]$Suffix = '',
    [switch]$SkipBriefing,    # dev: override ui/pregame.menu so the mission starts by itself (no "Click to Start the Mission")
    [switch]$NoBank2,         # dev: build WITHOUT the second body (maps/coop_anims2.gsc + animtrees/coop_puppet2.atr: the pistol poses on a second animation tree, see docs/BUGS.md)
    [switch]$Install,         # installer mode (a player's PC): no python, no dev leftovers; the archive is built into <TestDir>\main from the PLAYER'S OWN game files
    [switch]$MainMenuOnly,    # hide the CO-OP button in the pause menu (patch_menu.py --mainonly); by default it is shown there too
    [switch]$AllowPartial,    # build even when a patch anchor is missing (dev only: the mod then silently lacks that feature)
    [string[]]$Levels = @()   # extra levels to override with the same mod (all use the net7/net5 body); 'all' = every playable SP level
)

$ErrorActionPreference = 'Stop'
$Bank2 = -not $NoBank2          # the second body is part of the mod
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.IO.Compression

function Get-FromIwd([string]$gameDir, [string]$entry) {
    foreach ($iwd in Get-ChildItem (Join-Path $gameDir 'main') -Filter 'iw_*.iwd') {   # stock archives only: an installed zz_coop archive is never read back
        $z = [IO.Compression.ZipFile]::OpenRead($iwd.FullName)
        try {
            $e = $z.Entries | Where-Object { $_.FullName -eq $entry } | Select-Object -First 1
            if ($e) {
                $sr = New-Object IO.StreamReader($e.Open())
                $t = $sr.ReadToEnd(); $sr.Close()
                return $t
            }
        } finally { $z.Dispose() }
    }
    throw "entry not found in any iwd: $entry"
}

$orig = Get-FromIwd $GameDir "maps/$Level.gsc"
Write-Host "original $Level.gsc : $($orig.Length) chars"

# A patch anchor that is not found used to end in Write-Warning: the mod was built anyway and silently
# lacked that feature (a whole level, the flag mirror, the shared mission failure, the campaign order).
# On an untested build that is worse than a failed build, so the default is fail-closed; -AllowPartial
# restores the old behaviour for experiments.
function RequirePatch([bool]$ok, [string]$what) {
    if ($ok) { return $true }
    if ($AllowPartial) { Write-Warning "$what - building anyway because of -AllowPartial (the mod will lack it)"; return $false }
    throw "patch anchor missing: $what. Refusing to build a mod that silently lacks it (use -AllowPartial to build anyway)."
}

# Replace only the first 'main()' (the entry point) with a renamed copy.
$mm = [regex]::Match($orig, '(?m)^main\s*\(\s*\)')
if (-not $mm.Success) { throw "main() not found in $Level.gsc" }
$idx = $mm.Index
$patched = $orig.Remove($idx, $mm.Length).Insert($idx, 'coop_orig_main()')
Write-Host "renamed entry point at offset $idx"

$probeBody = @"

// ============================================================
// cod2-coop probe hook (built $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
// Observes only: prints the local player origin/angles/health every 0.5 s to the
// console log via println. (iprintlnbold is not used: the engine warns about
// non-localized game message strings and it spams the screen.)
// ============================================================
main()
{
    thread coop_probe();
    coop_orig_main();
}

coop_probe()
{
    while (!isdefined(level.player))
        wait 0.25;

    p = level.player;
    i = 0;
    while (i < 240)
    {
        org = p.origin;
        ang = p.angles;
        line = "COOPPROBE n=" + i + " x=" + org[0] + " y=" + org[1] + " z=" + org[2] + " yaw=" + ang[1] + " hp=" + p.health;
        iprintln(line);
        i = i + 1;
        wait 0.5;
    }
    iprintln("COOPPROBE done");
}
"@

# v2: the puppet. Everything here uses functions that the game's own scripts already
# call (checked against the shipped .gsc set on 2026-11-13):
#   spawn("script_model", org)  - 60 scripts      setModel("xmodel/...") - 87
#   anglestoforward(angles)     - 120            precacheModel          - 168
#   hide()                      - 41             delete()               - 69
# The model is precached in main(), before the original entry point, because the engine
# only accepts precache during level load.
$puppetBody = @"

// ============================================================
// cod2-coop puppet hook (built $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
// Stage 1 of the vertical slice: create a second body in the level, move it, remove it,
// logging every step. No networking yet - the point is that the engine accepts a
// script_model standing in for player 2.
// ============================================================
main()
{
    precacheModel("xmodel/playerbody_russian_padded01");
    thread coop_puppet();
    coop_orig_main();
}

coop_puppet()
{
    while (!isdefined(level.player))
        wait 0.1;

    p = level.player;
    wait 2.0;

    org = p.origin;
    ang = p.angles;
    fwd = anglestoforward(ang);
    px = org[0] + fwd[0] * 64;
    py = org[1] + fwd[1] * 64;
    pz = org[2];
    iprintln("COOP2 spawn-request x=" + px + " y=" + py + " z=" + pz);

    puppet = spawn("script_model", (px, py, pz));
    if (!isdefined(puppet))
    {
        iprintln("COOP2 ERROR spawn returned undefined");
        return;
    }
    puppet setModel("xmodel/playerbody_russian_padded01");
    por = puppet.origin;
    iprintln("COOP2 spawned puppet x=" + por[0] + " y=" + por[1] + " z=" + por[2]);

    i = 0;
    while (i < 30)
    {
        nx = px + i * 8;
        puppet setOrigin((nx, py, pz));
        por = puppet.origin;
        org = p.origin;
        iprintln("COOP2 move n=" + i + " puppet=" + por[0] + " " + por[1] + " " + por[2] + " player=" + org[0] + " " + org[1] + " " + org[2]);
        i = i + 1;
        wait 0.5;
    }

    puppet hide();
    iprintln("COOP2 hidden");
    wait 1.0;
    puppet delete();
    iprintln("COOP2 deleted, done");
}
"@

# v3: a puppet that follows the player. `setOrigin` is a player-only command in CoD2
# ("entity N is not a player" - runtime error, session 1), so the position is written as
# an entity field instead, the way the shipped scripts move script_models around.
$followBody = @"

// ============================================================
// cod2-coop puppet v3 (built $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
// Spawns a second soldier beside the player and makes it follow him, logging both
// origins. Position is written with 'puppet.origin = (...)' because the setOrigin
// script command is restricted to player entities in this build.
// ============================================================
main()
{
    precacheModel("xmodel/playerbody_russian_padded01");
    thread coop_follow();
    coop_orig_main();
}

coop_follow()
{
    while (!isdefined(level.player))
        wait 0.1;

    p = level.player;
    wait 2.0;

    org = p.origin;
    ang = p.angles;
    fwd = anglestoforward(ang);
    rx = fwd[1];
    ry = 0 - fwd[0];
    px = org[0] + rx * 40;
    py = org[1] + ry * 40;
    pz = org[2];

    puppet = spawn("script_model", (px, py, pz));
    if (!isdefined(puppet))
    {
        iprintln("COOP3 ERROR spawn returned undefined");
        return;
    }
    puppet setModel("xmodel/playerbody_russian_padded01");
    por = puppet.origin;
    iprintln("COOP3 spawned puppet=" + por[0] + " " + por[1] + " " + por[2]);

    i = 0;
    while (i < 300)
    {
        org = p.origin;
        ang = p.angles;
        fwd = anglestoforward(ang);
        rx = fwd[1];
        ry = 0 - fwd[0];
        nx = org[0] + rx * 40;
        ny = org[1] + ry * 40;
        nz = org[2];
        puppet.origin = (nx, ny, nz);
        por = puppet.origin;
        iprintln("COOP3 n=" + i + " puppet=" + por[0] + " " + por[1] + " " + por[2] + " player=" + org[0] + " " + org[1] + " " + org[2]);
        i = i + 1;
        wait 0.2;
    }
    iprintln("COOP3 loop finished");
}
"@

# v5: make the puppet look like a soldier. A bare script_model renders the body mesh in
# bind pose with no head, because the head is a separate model attached to tag_head and
# the animation comes from the AI/animation tree. makeFakeAI() is documented by the
# engine's own error string ("makeFakeAI must be applied to a script_model"), and heads
# are attached exactly as the shipped character scripts do: attach(model, tag).
# Each step is logged BEFORE it runs, so the log pinpoints the call that gets rejected.
$charBody = @"

// ============================================================
// cod2-coop puppet v8 (built $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
// body + head + makeFakeAI, then follow the player.
// ============================================================
main()
{
    precacheModel("xmodel/playerbody_russian_padded01");
    precacheModel("xmodel/head_russian_winter_volsky");
    thread coop_char();
    coop_orig_main();
}

coop_char()
{
    while (!isdefined(level.player))
        wait 0.1;

    p = level.player;
    wait 2.0;

    org = p.origin;
    ang = p.angles;
    fwd = anglestoforward(ang);
    rx = fwd[1];
    ry = 0 - fwd[0];
    px = org[0] - fwd[0] * 96;
    py = org[1] - fwd[1] * 96;
    pz = org[2];

    puppet = spawn("script_model", (px, py, pz));
    if (!isdefined(puppet))
    {
        iprintln("COOP8 ERROR spawn returned undefined");
        return;
    }
    iprintln("COOP8 step1 spawned");

    puppet setModel("xmodel/playerbody_russian_padded01");
    iprintln("COOP8 step2 body model set");

    puppet attach("xmodel/head_russian_winter_volsky", "", true);
    iprintln("COOP8 step3 head attached");

    puppet makeFakeAI();
    iprintln("COOP8 step4 makeFakeAI ok");

    i = 0;
    while (i < 300)
    {
        org = p.origin;
        ang = p.angles;
        fwd = anglestoforward(ang);
        rx = fwd[1];
        ry = 0 - fwd[0];
        nx = org[0] + rx * 40;
        ny = org[1] + ry * 40;
        nz = org[2];
        puppet.origin = (nx, ny, nz);
        por = puppet.origin;
        if (i < 3)
            iprintln("COOP8 follow n=" + i + " puppet=" + por[0] + " " + por[1] + " " + por[2] + " player=" + org[0] + " " + org[1] + " " + org[2]);
        i = i + 1;
        wait 0.2;
    }
    iprintln("COOP8 loop finished");
}
"@

$netBody = @"

// ============================================================
// cod2-coop net hook (built $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
// This is the variant that was MISSING from the repo while B1 was open: the build that
// reads coop_px/py/pz from the bridge. One build separates the two candidate causes of B1
// and fixes B3 at the same time:
//   * it creates the cvars the bridge writes into AND logs what getcvarfloat() returns,
//     so "the script never sees the value" is distinguishable from "the value arrives but
//     the model does not move";
//   * it moves the puppet with moveTo() - the engine's own mover, used by 109 shipped
//     script calls - instead of assigning .origin;
//   * it takes z from the player, not from the packet, so the puppet stands on the ground.
// Acceptance: a COOPN line whose "puppet=" part changes over time while "read=" matches
// what the bridge wrote.
// ============================================================
main()
{
    precacheModel("xmodel/playerbody_russian_padded01");
    precacheModel("xmodel/head_russian_winter_volsky");
    thread coop_net();
    coop_orig_main();
}

coop_net()
{
    // created here, at level start, so the bridge can resolve them by name text
    setcvar("coop_px", "0.000000000000000000");
    setcvar("coop_py", "0.000000000000000000");
    setcvar("coop_pz", "0.000000000000000000");
    setcvar("coop_cal", "1.000000000000000000");

    while (!isdefined(level.player))
        wait 0.1;

    p = level.player;
    wait 2.0;

    puppet = spawn("script_model", p.origin);
    if (!isdefined(puppet))
    {
        iprintln("COOPN ERROR spawn returned undefined");
        return;
    }
    puppet setModel("xmodel/playerbody_russian_padded01");
    puppet attach("xmodel/head_russian_winter_volsky", "", true);
    puppet makeFakeAI();
    por = puppet.origin;
    iprintln("COOPN spawn puppet=" + por[0] + " " + por[1] + " " + por[2]);

    i = 0;
    k = 0;
    while (i < 1200)
    {
        rx = getcvarfloat("coop_px");
        ry = getcvarfloat("coop_py");
        rz = getcvarfloat("coop_pz");
        po = p.origin;

        if (rx != 0 || ry != 0)
            puppet moveTo((rx, ry, po[2]), 0.2);

        por = puppet.origin;

        k = k + 1;
        if (k >= 10)
        {
            iprintln("COOPN n=" + i + " read=" + rx + " " + ry + " " + rz + " puppet=" + por[0] + " " + por[1] + " " + por[2] + " player=" + po[0] + " " + po[1] + " " + po[2]);
            k = 0;
        }
        i = i + 1;
        wait 0.2;
    }
    iprintln("COOPN loop finished");
}
"@

$net2Body = @"

// ============================================================
// cod2-coop net hook v2 (built $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
// Builds on the working net variant (B1 fixed: moveTo instead of .origin). Adds:
//   * the engine's own character setup (B2): character\...::main() then makeFakeAI(),
//     exactly the order the shipped drone_*_spawn() uses. Gives model + head + helmet
//     and the animation tree, instead of a bare script_model in bind pose;
//   * ground height (B3): bulletTrace down from above the target to below the player,
//     so the soldier stands on the terrain instead of inheriting the player's z;
//   * removal: no new packet for ~30 s and the puppet deletes itself (slice step 3);
//   * a readback channel: what getcvarfloat() actually returned is written into
//     coop_rx/coop_ry/coop_rz, which the bridge logs - acceptance without a human eye.
// ============================================================
main()
{
    character\russian_winter_trench_volskey::precache();
    thread coop_net2();
    coop_orig_main();
}

coop_net2()
{
    // Padded on purpose: the bridge sprintf()s a formatted float into these strings in place,
    // so the allocation must be longer than any value it will hold ("-2047.462" is 9 chars).
    // "0.000" is too short and corrupts the heap.
    setcvar("coop_px", "0.000000000000000000000000000000");
    setcvar("coop_py", "0.000000000000000000000000000000");
    setcvar("coop_pz", "0.000000000000000000000000000000");
    setcvar("coop_cal", "1.000000000000000000000000000000");
    setcvar("coop_rx", "none");
    setcvar("coop_ry", "none");
    setcvar("coop_rz", "none");
    // try to get a real log file; if the engine only opens it at startup this is a no-op
    setcvar("logfile", "2");

    while (!isdefined(level.player))
        wait 0.1;

    if (getcvar("mapname") == "libya" || getcvar("mapname") == "88ridge")
        return;
    p = level.player;
    wait 0.4;

    // Wait for the first packet before spawning. The earlier build spawned immediately and then
    // deleted the soldier after 30 s of silence - which is exactly what happens while the bridge
    // has not been injected yet, so the puppet vanished before it was ever driven.
    rx = getcvarfloat("coop_px");
    ry = getcvarfloat("coop_py");
    i = 0;
    while ((rx == 0 && ry == 0) && i < 7500)
    {
        rx = getcvarfloat("coop_px");
        ry = getcvarfloat("coop_py");
        i = i + 1;
        wait 0.08;
    }
    if (rx == 0 && ry == 0)
    {
        iprintln("COOPN2 no packets within 10 minutes, not spawning");
        return;
    }

    po = p.origin;
    tr = bulletTrace((rx, ry, po[2] + 512), (rx, ry, po[2] - 1024), false, undefined);
    gz = po[2];
    if (tr["fraction"] < 1)
        gz = tr["position"][2];

    puppet = spawn("script_model", (rx, ry, gz));
    if (!isdefined(puppet))
    {
        iprintln("COOPN2 ERROR spawn returned undefined");
        return;
    }
    puppet character\russian_winter_trench_volskey::main();
    puppet makeFakeAI();
    por = puppet.origin;
    iprintln("COOPN2 spawn puppet=" + por[0] + " " + por[1] + " " + por[2]);
    setcvar("coop_rx", "spawned");

    lastx = rx;
    lasty = ry;
    still = 0;
    i = 0;
    k = 0;
    while (i < 3000)
    {
        rx = getcvarfloat("coop_px");
        ry = getcvarfloat("coop_py");

        if (rx != lastx || ry != lasty)
        {
            po = p.origin;
            tr = bulletTrace((rx, ry, po[2] + 512), (rx, ry, po[2] - 1024), false, undefined);
            gz = po[2];
            if (tr["fraction"] < 1)
                gz = tr["position"][2];

            puppet moveTo((rx, ry, gz), 0.2);
            lastx = rx;
            lasty = ry;
            still = 0;
        }
        else
        {
            still = still + 1;
        }

        // removal is part of the slice, but only once the peer has actually moved it
        if (still > 150)
        {
            setcvar("coop_rx", "removing");
            puppet hide();
            wait 0.5;
            puppet delete();
            setcvar("coop_rx", "removed");
            iprintln("COOPN2 removed after 30 s without packets");
            return;
        }

        k = k + 1;
        if (k >= 10)
        {
            // string copy, not a float concatenation: setcvar("x", "" + float) stores an empty
            // string in this engine, which is why the earlier readback channel was always ''
            setcvar("coop_rx", getcvar("coop_px"));
            por = puppet.origin;
            iprintln("COOPN2 n=" + i + " read=" + rx + " " + ry + " puppet=" + por[0] + " " + por[1] + " " + por[2]);
            k = 0;
        }
        i = i + 1;
        wait 0.2;
    }
    iprintln("COOPN2 loop finished");
}
"@

# net3 = net2 + idle animation (B2). Recipe copied from the shipped maps\_drones.gsc: bind the
# "fakeshooters" tree, useAnimTree(#animtree), loop a flagged idle knob. setFlaggedAnimKnob does not
# touch the origin, so moveTo keeps driving the puppet. Risk: a bad identifier fails the level load.
$net3Body = $net2Body -replace '(?m)^coop_net2\(\)', "#using_animtree(`"fakeshooters`");`ncoop_net2()"
$net3Body = $net3Body -replace '(puppet makeFakeAI\(\);)', "`$1`n    puppet useAnimTree(#animtree);`n    puppet thread coop_idle();"
$net3Body += @"

coop_idle()
{
    self endon("death");
    while (isdefined(self))
    {
        self setFlaggedAnimKnob("coop_idle", %stand_alert_1);
        self waittillmatch("coop_idle", "end");
    }
}
"@

# net4 = net3 with a live pose selector: the GSC polls the cvar coop_anim (type `set coop_anim 3` in
# the console) and restarts the matching animation, so poses can be compared without rebuilding or
# restarting the game. Anim identifiers are fixed at compile time, hence the list below.
#   0-2 stand_alert_1..3   3 stand_aim_straight   4 crouch_aim_straight   5 stand_shoot_auto_straight
#   6 stand_shoot_straight 7 crouch_shoot_auto_straight   8 reload_stand_rifle
$net4Body = $net2Body -replace '(?m)^coop_net2\(\)', "#using_animtree(`"coop_puppet`");`ncoop_net2()"
$net4Body = $net4Body -replace '(puppet makeFakeAI\(\);)', "`$1`n    puppet useAnimTree(#animtree);`n    puppet thread coop_pose();"
# weapon: the aim poses put the hands on a rifle, but a bare script_model has none. Same call as the
# shipped drone_allies_assignWeapon (russian campaign: "ppsh" or "SVT40"); precached in main().
$net4Body = $net4Body -replace '(puppet thread coop_pose\(\);)', "`$1`n    puppet attach(getWeaponModel(`"ppsh`"), `"tag_weapon_right`");"
$net4Body = $net4Body -replace '(character\\russian_winter_trench_volskey::precache\(\);)', "`$1`n    precacheItem(`"ppsh`");"
# the in-loop ground trace must ignore the puppet itself, or it hits the puppet's head (the "elevator")
$net4Body = $net4Body -replace '(?m)^(\s{12}tr = bulletTrace\(.*?), false, undefined\);', '$1, false, puppet);'
$net4Body = $net4Body -replace '(setcvar\("coop_rz", "none"\);)', "`$1`n    setcvar(`"coop_anim`", `"0000000001`");"   # default pose 1 (calm idle)
$net4Body += @"

coop_pose()
{
    self endon("death");
    cur = -1;
    while (isdefined(self))
    {
        a = getcvarint("coop_anim");
        if (a != cur)
        {
            cur = a;
            if (a == 1)      self setFlaggedAnimKnobRestart("coop_pose", %stand_alert_2, 1, 0.2, 1);
            else if (a == 2) self setFlaggedAnimKnobRestart("coop_pose", %stand_alert_2, 1, 0.2, 1);
            else if (a == 3) self setFlaggedAnimKnobRestart("coop_pose", %stand_aim_straight, 1, 0.2, 1);
            else if (a == 4) self setFlaggedAnimKnobRestart("coop_pose", %crouch_aim_straight, 1, 0.2, 1);
            else if (a == 5) self setFlaggedAnimKnobRestart("coop_pose", %stand_shoot_auto_straight, 1, 0.2, 1);
            else if (a == 6) self setFlaggedAnimKnobRestart("coop_pose", %stand_shoot_straight, 1, 0.2, 1);
            else if (a == 7) self setFlaggedAnimKnobRestart("coop_pose", %crouch_shoot_auto_straight, 1, 0.2, 1);
            else if (a == 8) self setFlaggedAnimKnobRestart("coop_pose", %reload_stand_rifle, 1, 0.2, 1);
            else             self setFlaggedAnimKnobRestart("coop_pose", %stand_alert_1, 1, 0.2, 1);
            iprintln("COOPN4 pose " + a);
        }
        wait 0.2;
    }
}
"@

# net5 = net4 + the local player's state published for the bridge to send to the peer, and the peer's
# yaw applied to the puppet. A GSC thread writes coop_lx/ly/lz/lyaw every 0.1 s as "p" + float (a bare
# float concatenated to "" gives an empty string in this engine; the bridge strips the p). The bridge
# sends them over UDP to the address in coop_peer.txt; the peer's bridge writes coop_px/py/pz/pyaw.
# The 30 s "no movement" removal is turned off: a peer standing still must not lose its puppet.
# (A real disconnect would need a heartbeat; not built yet.)
$net5Body = $net4Body
$net5Body = $net5Body -replace '(setcvar\("coop_anim", "0000000001"\);)', "`$1`n    setcvar(`"coop_pyaw`", `"0.000000000000000000000000000000`");"
$net5Body = $net5Body -replace '(?m)^(\s*)(// removal is part of the slice)', "`$1puppet rotateTo((0, getcvarfloat(`"coop_pyaw`"), 0), 0.2);`n`$1`$2"
$net5Body = $net5Body -replace 'still > 150', 'still > 99999999'
$net5Body = $net5Body -replace '(thread coop_net2\(\);)', "`$1`n    thread coop_publish();"
# not solid: the puppet used to block the real player (a peer standing in a doorway locked the other
# player in, as the test bot did). setcontents(0) is what the shipped duhoc_assault does for its
# makeFakeAI actors; players then walk through each other. Side effect: bullets pass through it too.
$net5Body = $net5Body -replace '(puppet attach\(getWeaponModel\("ppsh"\), "tag_weapon_right"\);)', "`$1`n    puppet setcontents(0);"

# latency: the puppet loop polled every 0.2 s and glided over 0.2 s, the publisher wrote every 0.1 s
# (about 0.6 s end to end). 0.05 s is one server frame. The main loop was capped at 3000 iterations
# (10 min at 0.2 s), which would now be 2.5 min, so the cap goes too.
$net5Body = $net5Body -replace '(?m)(i = i \+ 1;\r?\n\s*)wait 0\.2;', '${1}wait 0.05;'
$net5Body = $net5Body -replace 'puppet moveTo\(\(rx, ry, gz\), 0\.2\);', 'puppet moveTo((rx, ry, gz), 0.1);'
$net5Body = $net5Body -replace '(getcvarfloat\("coop_pyaw"\), 0\), )0\.2\);', '${1}0.1);'
$net5Body = $net5Body -replace 'while \(i < 3000\)', 'while (i < 100000000)'
$net5Body = $net5Body -replace '\(rx == 0 && ry == 0\) && i < 3000\)', '(rx == 0 && ry == 0) && i < 100000000)'   # also waits 0.05 now: keep "wait for the peer" unbounded
# acceptance by log: coop_rx carries the PUPPET's real origin (net4 copied the coop_px string, which
# only proved the cvar path), once a second; the on-screen line every 20 iterations is enough
$net5Body = $net5Body -replace 'setcvar\("coop_rx", getcvar\("coop_px"\)\);(\r?\n\s*)por = puppet\.origin;', 'por = puppet.origin;${1}setcvar("coop_rx", "p" + por[0] + " " + por[1] + " " + por[2]);'
$net5Body = $net5Body -replace 'if \(k >= 10\)', 'if (k >= 20)'
$net5Body = $net5Body -replace '(?m)^(\s*)iprintln\("COOPN2 n=" \+ i[^\r\n]*\r?\n', ''
$net5Body = $net5Body -replace '(?m)^(\s*)iprintln\("COOPN2 spawn puppet=[^\r\n]*\r?\n', ''
$net5Body += @"

coop_publish()
{
    setcvar("coop_lx", "p0.000000");
    setcvar("coop_ly", "p0.000000");
    setcvar("coop_lz", "p0.000000");
    setcvar("coop_lyaw", "p0.000000");
    while (!isdefined(level.player))
        wait 0.1;
    for (;;)
    {
        po = level.player.origin;
        an = level.player getplayerangles();
        setcvar("coop_lx", "p" + po[0]);
        setcvar("coop_ly", "p" + po[1]);
        setcvar("coop_lz", "p" + po[2]);
        setcvar("coop_lyaw", "p" + an[1]);
        wait 0.05;
    }
}
"@

# net6 = net5 + a call to the bridge's own GSC built-ins (proxy hooks the engine's name lookup; see docs/ENGINE.md). A PROBE, not the release:
# the compiler resolves the names when the script is compiled, so this mod REFUSES to load (script error: unknown function) unless
# the d3d9 proxy has installed its hooks. net5 stays the release until the hooks are proven in the game.
$net6Body = $net5Body -replace 'thread coop_publish\(\);', 'thread coop_chan_publish();'
$net6Body = $net6Body -replace '(setcvar\("coop_anim", "0000000001"\);)', "`$1`n    probe_v = coop_version();`n    probe_p = coop_ping(41);`n    iprintln(`"COOPN6 bridge=`" + probe_v + `" ping(41)=`" + probe_p);`n    thread coop_probe_loop();"
# a call every 5 s for the whole mission: replacing the bridge file mid-mission must keep reaching the NEW bridge through the proxy's stub
$net6Body += @"

coop_chan_publish()
{
    while (!isdefined(level.player))
        wait 0.1;
    for (;;)
    {
        an = level.player getplayerangles();
        coop_publish_state(level.player.origin, an[1]);
        wait 0.05;
    }
}

coop_probe_loop()
{
    i = 100;
    for (;;)
    {
        wait 5;
        r = coop_ping(i);
        i = i + 1;
        r = coop_ping(coop_peer_seq());
        d = distance(coop_peer_state(), level.player.origin);
        r = coop_ping(int(d));
    }
}
"@

# net7 = net5 + the script channel, NO probe calls (the release candidate): the local player is published by coop_publish_state and the puppet reads the peer through the built-ins (coop_peer_state / coop_peer_yaw) instead of getcvarfloat on strings the
# bridge wrote. Same puppet code, only the three reads change. Needs the proxy hooks (like net6).
$net7Body = $net5Body -replace 'thread coop_publish\(\);', 'thread coop_chan_publish();'
$net7Body = $net7Body -replace '(?m)^(\s*)coop_orig_main\(\);', "`$1coop_apply_host_skill();`n`$1coop_barrier_now();`n`$1setcvar(`"coop_ver`", `"1.3 | `" + coop_modver());`n`$1coop_orig_main();"
# the puppet wears the soldier of the campaign of the map (the player looks different from map to map): done BEFORE the new functions are appended
$net7Body = $net7Body -replace 'puppet character\\russian_winter_trench_volskey::main\(\);', 'coop_dress(puppet);'
$net7Body = $net7Body -replace 'character\\russian_winter_trench_volskey::precache\(\);', 'coop_precache_character();'
$net7Body += @"

coop_grenade_count()
{
    g = getentarray("grenade", "classname");
    n = 0;
    for (i = 0; i < g.size; i++)
    {
        if (distance(g[i].origin, level.player.origin) < 160)
            n = n + 1;
    }
    return n;
}

coop_watch_grenade()
{
    for (;;)
    {
        level.player waittill("grenade_fire", gr, wn);
        level.coop_evc = level.coop_evc + 1;
        level.coop_evt = level.coop_evc * 8 + 2;
    }
}

// a grenade of the local player appeared next to him (it left the hand; a held/cooked grenade appears only when thrown): the throw event for the puppet's
// animation, its start (relative to him), its velocity (two samples 0.05 s apart) and its kind go to the partner. The notify "grenade_fire" never came here.
coop_grenade_watch()
{
    while (!isdefined(level.player))
        wait 0.1;
    for (;;)
    {
        wait 0.05;
        g = getentarray("grenade", "classname");
        for (i = 0; i < g.size; i++)
        {
            if (isdefined(g[i].coop_seen))
                continue;
            g[i].coop_seen = true;
            if (distance(g[i].origin, level.player.origin) > 150)
                continue;
            level.coop_evc = level.coop_evc + 1;
            level.coop_evt = level.coop_evc * 8 + 2;
            thread coop_grenade_track(g[i]);
        }
    }
}

coop_grenade_track(best)
{
    pl = level.player.origin;
    o0 = best.origin;
    kind = 0;
    if (isdefined(best.model))
    {
        mn = tolower(best.model);
        for (k = 0; k + 5 <= mn.size; k++)
        {
            if (getsubstr(mn, k, k + 5) == "smoke")
                kind = 1;
        }
    }
    vel = (0, 0, 0);
    for (t = 0; t < 8; t++)
    {
        wait 0.05;
        if (!isdefined(best))
            return;
        o1 = best.origin;
        vel = ((o1[0] - o0[0]) * 20, (o1[1] - o0[1]) * 20, (o1[2] - o0[2]) * 20);
        if (length(vel) > 80)
            break;
        o0 = o1;
    }
    if (length(vel) <= 80)
        return;
    k = coop_char_kind();
    gw = "";
    if (isdefined(best.model))
    {
        gm = tolower(best.model);
        for (q = 0; q + 6 <= gm.size; q++)
        {
            s6 = getsubstr(gm, q, q + 6);
            if (s6 == "potato")
                gw = "potato";
            if (s6 == "german")
                gw = "stielhandgranate";
            if (s6 == "russia")
                gw = "rgd-33russianfrag";
            if (s6 == "britis")
                gw = "mk1britishfrag";
            if (s6 == "mk2fra")
                gw = "fraggrenade";
        }
    }
    if (kind == 1)
    {
        wn = "smoke_grenade_american";
        if (k == "british_a" || k == "british_n")
            wn = "smoke_grenade_british";
        else if (k == "russian")
            wn = "smoke_grenade_russian";
    }
    else
    {
        wn = "fraggrenade";
        if (k == "british_a" || k == "british_n")
            wn = "mk1britishfrag";
        else if (k == "russian")
            wn = "rgd-33russianfrag";
        if (gw != "")
            wn = gw;
    }
    coop_send_grenade(wn, (o0[0] - pl[0], o0[1] - pl[1], o0[2] - pl[2]), vel);
}

// a grenade of the partner: the engine's own projectile is tried first (magicbullet with the grenade weapon)
coop_grenade_recv()
{
    while (!isdefined(level.player))
        wait 0.1;
    for (;;)
    {
        wait 0.05;
        gn = coop_pop_grenade();
        if (gn == "")
            continue;
        go = coop_grenade_org();
        gv = coop_grenade_vel();
        base = level.coop_puppet_origin;
        if (!isdefined(base))
            continue;
        st = (base[0] + go[0], base[1] + go[1], base[2] + go[2]);
        thread coop_fake_grenade(gn, st, gv);
    }
}

// libya: both players drive a tank of their own. The first one is the level's (the host sits in it), the guest sits in a second one spawned here.
// The partner's tank is a plain model that follows his reports (a vehicle entity cannot be moved from script: .origin is ignored and an empty one sinks).
coop_tank_main()
{
    if (getcvar("mapname") != "libya" && getcvar("mapname") != "88ridge")      // the two missions where the player drives a tank of his own
        return;
    // as soon as the level has seated the player in its tank (about 3 s after the start), not after a fixed long wait
    pa = undefined;
    for (n = 0; n < 150 && !isdefined(pa); n++)
    {
        wait 0.1;
        if (isdefined(level.playervehicle) && isdefined(level.playervehicle.classname) && level.playervehicle.classname == "script_vehicle")
            pa = level.playervehicle;
    }
    if (!isdefined(pa))
        return;
    // the level's own set-up threads (playerturretsetup, apply_player_rumble: "wait 1", then they read level.playervehicle) must run first:
    // a swap before that leaves them with no player vehicle (thousands of script runtime errors on the guest PC, 0.9.25-0.9.27)
    wait 1.8;
    guest = (coop_is_guest() == 1 || getcvar("coop_tank_guest") == "1");
    mine = pa;
    if (guest)
    {
        r = anglestoright(pa.angles);
        o = (pa.origin[0] + r[0] * 400, pa.origin[1] + r[1] * 400, pa.origin[2] + 20);
        pb = spawnvehicle(pa.model, "coop_tank", "crusader_player", o, pa.angles);
        if (!isdefined(pb))
            return;
        // what the level's own vehicle setup does for a vehicle placed in the map
        pb.vehicletype = "crusader_player";
        pb.simpletype = "tank";
        pb thread [[level.vehicleInitThread["crusader_player"][pa.model]]]();
        pb maps\_vehicledrive::setup_vehicle_tank();
        // no AI aiming/firing (the engine ignores a spawnflags assignment): the attack loops end when these two are false
        pb.script_turret = false;
        pb.script_attackai = false;
        wait 0.5;
        // the same MG set-up as the level's own playerturretsetup(): the player's MG, no second one
        newarray = [];
        for (i = 0; i < pb.mgturret.size; i++)
        {
            pb.mgturret[i].isplayerturret = true;
            if (i == 1)
                pb.mgturret[i] delete();
            else
                newarray[newarray.size] = pb.mgturret[i];
        }
        pb.mgturret = newarray;
        mine = pb;
        pa useby(level.player);
        for (k = 0; k < 30 && isdefined(pa getvehicleowner()); k++)
            wait 0.1;
        pa maps\_vehicledrive::vehicle_exit();
        mine thread maps\_vehicledrive::vehicle_wait(true);
        wait 0.3;
        // the entry above reads the owner at once: on a slow PC the seat is not taken yet and it then treats it as an exit. Make sure.
        for (k = 0; k < 20; k++)
        {
            ow = mine getvehicleowner();
            if (isdefined(ow) && ow == level.player)
                break;
            mine useby(level.player);
            wait 0.3;
        }
        if (!isdefined(level.playervehicle) || level.playervehicle != mine)
        {
            level.playervehicle = mine;
            level.playeronvehicle = true;
            mine thread maps\_vehicledrive::vehicle_enter();
        }
        iprintln("COOPT seated after " + k + " retries");
        // the level's own tank is not used any more: the partner's model stands in its place
        pa hide();
    }
    // The copy of the partner tank is a static model with the detailed Crusader mesh: a real script_vehicle
    // looked wrong (blocky model, spawned inside the player, fell through the ground) and its engine-driven
    // tracks could not make up for that.
    ghost = spawn("script_model", (pa.origin[0] + 600, pa.origin[1], pa.origin[2]));
    ghost setmodel("xmodel/vehicle_crusader2_static");
    thread coop_tank_publish(mine);
    thread coop_tank_follow(ghost);
    iprintln("COOPT tanks ready, guest=" + guest);
}

coop_tank_publish(tank)
{
    tank.coop_fires = 0;
    tank thread coop_tank_count_fire();
    for (;;)
    {
        wait 0.05;
        if (!isdefined(tank))
            return;
    coop_send_tank(tank.origin, tank.angles, level.player.angles, tank.coop_fires);   // the view angles are the turret direction in a tank (tag_turret does not exist on this model)
    }
}

coop_tank_count_fire()
{
    self endon("death");
    for (;;)
    {
        self waittill("turret_fire");
        self.coop_fires = self.coop_fires + 1;
    }
}

coop_tank_follow(ghost)
{
    base = ghost.origin;
    baseang = ghost.angles;
    ghost hide();
    lastfire = coop_tank_fire();
    shown = 0;
    spd = 0;
    lp = undefined;
    lt = 0;
    snd = 0;
    nextdust = 0;
    // Movement of the partner's tank copy. The vehicle is simulated by the engine, so the copy is driven by
    // moveTo() and NOT by writing .origin (that made the engine fight it: the constant shaking) and not by
    // rotateTo() while moving (that fought the steering: the copy jumped around). moveTo with a 0.2 s
    // interpolation lets the engine drive at the real speed with its own acceleration and steering, so the
    // hull turns because it is going there - a tracked vehicle cannot slide sideways, which is what made the
    // old 0.06 s version look like ice. A stationary hull turn (the partner rotating in place, the position
    // barely changes) is the only case where we rotate the hull ourselves.
    for (;;)
    {
        wait 0.05;
        if (coop_tank_age() > 3000)
        {
            // the partner's tank is gone (or no packets): its engine falls silent
            if (snd != 0)
            {
                ghost stoploopsound();
                snd = 0;
            }
            continue;
        }
        p = coop_tank_pos();
        if (coop_peer_solo())
        {
            // solo test only: the copy stands 500 units east (the height is the partner's own: a ground trace here hit other vehicles and made it jump)
            p = (p[0] + 500, p[1], p[2]);
        }
        if (!shown)
        {
            shown = 1;
            ghost.origin = p;
            ghost rotateTo(coop_tank_ang(), 0.1);
            ghost show();
        }

        // speed of the partner's tank from the packets (units a second, smoothed): the engine sound (idle / moving) and the dust of the tracks follow it
        now = gettime();
        if (!isdefined(lp))
        {
            lp = p;
            lt = now;
        }
        else if (now - lt >= 100)
        {
            sp = distance((p[0], p[1], 0), (lp[0], lp[1], 0)) / ((now - lt) / 1000);
            spd = spd * 0.6 + sp * 0.4;
            lp = p;
            lt = now;
        }
        want = snd;
        if (spd > 35 || (snd == 2 && spd > 20))
            want = 2;
        else
            want = 1;
        if (want != snd)
        {
            snd = want;
            ghost stoploopsound();
            if (isdefined(level.coop_tank_snd))
            {
                if (snd == 2)
                    ghost playloopsound(level.coop_tank_snd[1]);
                else
                    ghost playloopsound(level.coop_tank_snd[0]);
            }
        }
        if (snd == 2 && isdefined(level.coop_fx_tread) && now >= nextdust)
        {
            nextdust = now + 120;
            gy = anglestoforward((0, ghost.angles[1], 0));
            gr = anglestoright((0, ghost.angles[1], 0));
            for (sd = -1; sd <= 1; sd += 2)
            {
                dp = ghost.origin + (gr[0] * 62 * sd - gy[0] * 75, gr[1] * 62 * sd - gy[1] * 75, 6);
                playfx(level.coop_fx_tread, dp, (0, 0, 1));
            }
        }

        cur = ghost.origin;
        d = distance((cur[0], cur[1], 0), (p[0], p[1], 0));

        // a jump no tank can drive (teleport, respawn, a new mission): snap instead of racing there
        if (d > 260)
        {
            ghost.origin = p;
            ghost rotateTo(coop_tank_ang(), 0.1);
            continue;
        }

        // The engine drives the copy to the packet position over 0.2 s, so it travels at the partner's real
        // speed with the engine's own acceleration and braking (the old 0.06 s window made it dart to every
        // packet - that was the ice). The hull angle is still ours: moveTo steers the vehicle along the path but
        // does not turn the body, and leaving the rotation out made the copy drive sideways.
        // the recoil of the partner's shot (coop_tank_kick): the hull rocks back and settles, pushed a little the other way
        hl = coop_tank_ang();
        kk = coop_tank_kick(ghost, hl[1]);
        ghost moveTo((p[0] + kk[2], p[1] + kk[3], p[2]), kk[4]);
        ghost rotateTo((hl[0] + kk[0], hl[1], hl[2] + kk[1]), kk[4]);
        f = coop_tank_fire();
        if (f != lastfire)
        {
            lastfire = f;
            ghost.coop_kick = gettime();
            thread coop_tank_shot(ghost, p, coop_tank_turret());
        }
    }
}

// the rocking of the copy of the partner's tank after his shot: [0] extra pitch, [1] extra roll, [2] [3] shift of the hull (x y), [4] the time the engine
// takes to get there. The kick acts along the direction the cannon points relative to the hull: a shot ahead rocks the nose, a shot to the side the roll.
// It fades out within one second.
coop_tank_kick(ghost, hullyaw)
{
    r = [];
    r[0] = 0;
    r[1] = 0;
    r[2] = 0;
    r[3] = 0;
    r[4] = 0.2;
    if (!isdefined(ghost.coop_kick))
        return r;
    dt = (gettime() - ghost.coop_kick) / 1000;
    if (dt >= 1.0)
        return r;
    fade = 1 - dt;
    osc = sin(dt * 576) * fade;
    ta = coop_tank_turret();
    rel = ta[1] - hullyaw;
    r[0] = 0 - 2.5 * cos(rel) * osc;
    r[1] = 2.5 * sin(rel) * osc;
    tf = anglestoforward((0, ta[1], 0));
    sh = 0 - 10 * fade * fade;
    r[2] = tf[0] * sh;
    r[3] = tf[1] * sh;
    r[4] = 0.1;
    return r;
}

// a shot of the partner's tank: muzzle fire and an explosion where the shell hits; damages enemies only
coop_tank_shot(ghost, p, ang)
{
    // The partner cannon. The crusader model has NO tags at all for us: gettagangles("tag_turret") and
    // gettagorigin("tag_flash") return undefined and the calls threw a script error (the console.log showed the
    // source line instead of a value), which is why there was no shot at all. So the muzzle is computed from the
    // hull origin along the turret direction - the turret direction now comes from the partner view angles,
    // which are exactly where the cannon points while he drives the tank.
    o = ghost.origin;
    // the copy is a static model: its barrel is one piece with the hull and cannot turn, so the shot must
    // come from where that barrel points, otherwise the flash hangs in the air beside the tank
    fw = anglestoforward(coop_tank_ang());
    mz = (o[0] + fw[0] * 118, o[1] + fw[1] * 118, o[2] + 78 + fw[2] * 118);        // the barrel tip (220 was far beyond the real barrel: measured on a screenshot)
    back = (o[0] - fw[0] * 60, o[1] - fw[1] * 60, o[2] + 20);                        // dust blown back by the blast

    ghost playsound("crusader_fire");
    if (isdefined(level.coop_fx_tankflash))
        playfx(level.coop_fx_tankflash, mz, fw);
    // no blow-back dust: on the static model it hung over the turret as a yellow sand cloud
    if (isdefined(level.coop_fx_tankdist))
        playfx(level.coop_fx_tankdist, mz);
    iprintln("COOPT shot hull=" + o[0] + " " + o[1] + " " + o[2] + " mz=" + mz[0] + " " + mz[1] + " " + mz[2] + " fw=" + fw[0] + " " + fw[1] + " " + fw[2]);

    aim = fw;
    if (isdefined(ang))
        aim = anglestoforward(ang);
    en = (mz[0] + aim[0] * 12000, mz[1] + aim[1] * 12000, mz[2] + aim[2] * 12000);
    tr = bullettrace(mz, en, false, ghost);
    hit = tr["position"];
    wait 0.4;
    if (isdefined(level.coop_fx_tankhit))
        playfx(level.coop_fx_tankhit, hit, (0, 0, 1));
    else if (isdefined(level.coop_fx_boom))
        playfx(level.coop_fx_boom, hit);
    earthquake(0.3, 0.6, hit, 700);
    ai = getaiarray("axis");
    for (i = 0; i < ai.size; i++)
    {
        if (!isdefined(ai[i]) || !isalive(ai[i]))
            continue;
        d = distance(ai[i].origin + (0, 0, 32), hit);
        if (d < 300)
            ai[i] doDamage(int(600 * (1 - d / 300)) + 20, hit);
    }
}
// START BARRIER: both PCs load a mission at different speeds, so the mission would begin at different moments on the two PCs (scripted scenes then
// diverge for good). This is called from main() BEFORE the mission's own script and does not wait: the bridge pauses the game at once (not one frame of
// the world runs, no sound), shows its own notice window and lets go when the partner has reached the same point in the same mission (or after 20 s).
// Off with the console variable coop_barrier "off"; nothing happens without a linked partner.
coop_barrier_now()
{
    if (getcvar("coop_barrier") == "off")
        return;
    if (coop_link_active() == 0)
        return;
    coop_barrier_begin(getcvar("mapname"), getcvarint("g_gameskill"), getcvarfloat("coop_barrier_delay"));    // the delay is a dev setting (pretend to load slower)
}

// the partner's grenade: our own flight (gravity, bounces off what bullettrace finds), then an explosion with fire/dust, sound, a shake and damage for ENEMIES only
// (the engine's magicbullet handles bullets only; the local player and friends are never hurt by it)
coop_fake_grenade(name, st, vel)
{
    smoke = 0;
    if (name == "smoke_grenade_american" || name == "smoke_grenade_british" || name == "smoke_grenade_russian" || name == "smoke_grenade_german")
        smoke = 1;
    // the throw animation of the puppet needs a moment to bring the arm forward: the grenade leaves the hand later than the event arrives
    wait 0.45;
    mdl = getweaponmodel(name);
    if (smoke)
        mdl = "xmodel/projectile_us_smoke_grenade";
    ent = spawn("script_model", st);
    if (!isdefined(ent))
        return;
    if (isdefined(mdl))
        ent setmodel(mdl);
    // diagnostics of the smoke-grenade spin bug (coop_debug 1): weapon, model, start and where it comes to rest
    if (isdefined(mdl))
        coop_dbg("COOPG fake " + name + " model " + mdl + " smoke=" + smoke + " start " + st + " vel " + vel);
    else
        coop_dbg("COOPG fake " + name + " has no weapon model, smoke=" + smoke);
    pos = st;
    v = vel;
    rest = 0;
    t = 0;
    ghud = undefined;
    gptr = undefined;
    lastdir = -1;
    if (!smoke && name != "potato")
    {
        ghud = newHudElem();
        ghud.alignX = "center";
        ghud.alignY = "middle";
        ghud.horzAlign = "center";
        ghud.vertAlign = "middle";
        ghud.x = 0;
        ghud.y = 55;
        ghud.alpha = 0;
        ghud setShader("hud_grenadeicon", 32, 32);
        gptr = newHudElem();
        gptr.alignX = "center";
        gptr.alignY = "middle";
        gptr.horzAlign = "center";
        gptr.vertAlign = "middle";
        gptr.x = 0;
        gptr.y = 32;
        gptr.alpha = 0;
        gptr setShader("coop_grenadeptr_00", 26, 26);
    }
    blink = 0;
    while (t < 3.4)
    {
        wait 0.05;
        t = t + 0.05;
        if (isdefined(ghud) && isdefined(level.player) && isalive(level.player))
        {
            if (distance(pos, level.player.origin) < 256)
            {
                pa = level.player getplayerangles();
                pf = anglestoforward((0, pa[1], 0));
                pr = anglestoright((0, pa[1], 0));
                dv = vectornormalize((pos[0] - level.player.origin[0], pos[1] - level.player.origin[1], 0));
                gx = dv[0] * pr[0] + dv[1] * pr[1];
                gy = 0 - (dv[0] * pf[0] + dv[1] * pf[1]);
                ghud moveOverTime(0.05);
                ghud.x = int(gx * 65);
                ghud.y = int(gy * 65);
                if (isdefined(gptr))
                {
                    gptr moveOverTime(0.05);
                    gptr.x = int(gx * 88);
                    gptr.y = int(gy * 88);
                    ax = abs(gx);
                    ay = abs(gy);
                    pdir = 0;
                    if (ay >= ax * 2.414)
                    {
                        if (gy < 0) pdir = 0;
                        else pdir = 4;
                    }
                    else if (ax >= ay * 2.414)
                    {
                        if (gx > 0) pdir = 2;
                        else pdir = 6;
                    }
                    else if (gx > 0 && gy < 0) pdir = 1;
                    else if (gx > 0 && gy >= 0) pdir = 3;
                    else if (gx <= 0 && gy >= 0) pdir = 5;
                    else pdir = 7;
                    if (pdir != lastdir)
                    {
                        lastdir = pdir;
                        gptr setShader("coop_grenadeptr_0" + pdir, 26, 26);
                    }
                }
                blink = blink + 1;
                if ((blink % 10) < 6)
                    ghud.alpha = 0.95;
                else
                    ghud.alpha = 0.35;
                if (isdefined(gptr))
                    gptr.alpha = ghud.alpha;
            }
            else
            {
                ghud.alpha = 0;
                if (isdefined(gptr))
                    gptr.alpha = 0;
            }
        }
        if (rest)
            continue;
        v = (v[0], v[1], v[2] - 40);
        np = (pos[0] + v[0] * 0.05, pos[1] + v[1] * 0.05, pos[2] + v[2] * 0.05);
        tr = bullettrace(pos, np, false, undefined);
        if (tr["fraction"] < 1)
        {
            n = tr["normal"];
            dp = v[0] * n[0] + v[1] * n[1] + v[2] * n[2];
            v = ((v[0] - 2 * dp * n[0]) * 0.4, (v[1] - 2 * dp * n[1]) * 0.4, (v[2] - 2 * dp * n[2]) * 0.4);
            tp = tr["position"];
            pos = (tp[0] + n[0] * 2, tp[1] + n[1] * 2, tp[2] + n[2] * 2);
            if (length(v) < 60)
            {
                rest = 1;
                v = (0, 0, 0);
                ent.origin = pos;
                ent.angles = (0, ent.angles[1], 90);
                coop_dbg("COOPG " + name + " at rest after " + t + " s at " + pos + " angles " + ent.angles);
                continue;
            }
        }
        else
            pos = np;
        ent moveTo(pos, 0.05);
    }
    if (isdefined(ghud))
        ghud destroy();
    if (isdefined(gptr))
        gptr destroy();
    if (name == "potato")
    {
        // the potato of the Russian missions is not a weapon: it just lands and is gone after a while
        wait 6;
        ent delete();
        return;
    }
    coop_dbg("COOPG " + name + " ends after " + t + " s, rest=" + rest + ", angles " + ent.angles);
    if (smoke)
        ent playsound("smokegrenade_explode_default");
    else
        ent playsound("grenade_explode_default");
    if (smoke)
    {
        if (isdefined(level.coop_fx_smoke))
            playfx(level.coop_fx_smoke, pos);
        if (isdefined(level.coop_fx_smoke2))
            playfx(level.coop_fx_smoke2, pos);
    }
    else
    {
        gs = bullettrace(pos + (0, 0, 24), pos - (0, 0, 40), false, undefined);
        surf = "";
        if (isdefined(gs["surfacetype"]))
            surf = gs["surfacetype"];
        coop_dbg("COOPG explosion surface='" + surf + "' at " + pos);
        if (isdefined(level.coop_fx_boom_hard) && (surf == "asphalt" || surf == "concrete" || surf == "brick" || surf == "rock" || surf == "metal" || surf == "plaster"))
            playfx(level.coop_fx_boom_hard, pos);
        else if (isdefined(level.coop_fx_boom))
            playfx(level.coop_fx_boom, pos);
        else if (isdefined(level.coop_fx_rifle))
            playfx(level.coop_fx_rifle, pos, (0, 0, 1));
        earthquake(0.25, 0.6, pos, 400);
        if (isdefined(level.player) && isalive(level.player))
        {
            gd = distance(pos, level.player.origin);
            if (gd < 256)
            {
                gt = bullettrace(pos + (0, 0, 8), level.player.origin + (0, 0, 32), false, undefined);
                if (gt["fraction"] >= 0.95)
                {
                    dmg = int(200 - (gd / 256) * 175);
                    if (dmg > 0)
                        level.player doDamage(dmg, pos);
                }
            }
        }
        ai = getaiarray("axis");
        for (i = 0; i < ai.size; i++)
        {
            if (!isdefined(ai[i]) || !isalive(ai[i]))
                continue;
            d = distance(ai[i].origin + (0, 0, 32), pos);
            if (d < 260)
                ai[i] doDamage(int(320 * (1 - d / 260)) + 10, pos);
        }
    }
    wait 0.1;
    ent delete();
}

coop_chan_publish()
{
    while (!isdefined(level.player))
        wait 0.1;
    level.coop_evc = 0;
    level.coop_evt = 0;
    if (!isdefined(level.coop_went))
        level.coop_went = [];
    r = coop_ping(7777);
    thread coop_enemy_watch();
    thread coop_world_auto_fix();
    thread coop_world_prune();
    thread coop_manual_save();
    thread coop_compass_partner();
    thread coop_world_recv();
    thread coop_friendly_fire_watch();
    thread coop_probe_scan();
    thread coop_probe_slots();
    thread coop_world_dump();
    thread coop_dev_view();
    thread coop_vehicle_watch();
    thread coop_kill_recv();
    thread coop_level_watch();
    thread coop_health_hud();
    thread coop_flag_sync();
    thread coop_trigger_watch();
    thread coop_grenade_recv();
    thread coop_grenade_watch();
    thread coop_tank_main();
    mpress = 0;
    lasttg = 0;
    lastdead = 0;
    lastwi = -1;
    awi = -1;
    lastammo = -1;
    lastclip = -1;
    autorl = 0;
    maxclip = 0;
    lastbp = 0;
    mgt = 0;
    lastrl = 0;
    level.coop_fc = 0;
    for (;;)
    {
        wn = tolower(level.player getcurrentweapon());
        wi = coop_weapon_id(wn);
        // on a placed machine gun: the partner sees the gunner pose (ids 28 stand / 29 prone: the mg42_bipod_* entries of the table)
        if (coop_mounted_mg())
        {
            wi = 28;
            if (level.player getstance() == "prone")
                wi = 29;
        }
        if (wi != lastwi)
        {
            lastwi = wi;
            if (wi == 0 && isdefined(wn) && wn != "" && tolower(wn) != "none")
                iprintln("COOPN weapon not in the table: [" + wn + "]");
        }
        // death: event type 5 once per death; the peer then loads its last save too (loadgame_continue), so both restart from a checkpoint
        dead = 0;
        if (isdefined(level.player.health) && level.player.health <= 0)
            dead = 1;
        if (dead && !lastdead && !isdefined(level.coop_induced))
        {
            level.coop_evc = level.coop_evc + 1;
            level.coop_evt = level.coop_evc * 8 + 5;
        }
        if (!dead)
            level.coop_induced = undefined;
        lastdead = dead;
        if (level.player ismeleeing())
        {
            if (!mpress)
            {
                mpress = 1;
                level.coop_evc = level.coop_evc + 1;
                level.coop_evt = level.coop_evc * 8 + 1;
            }
        }
        else
            mpress = 0;
        an = level.player getplayerangles();
        // a shot event for every real shot (the ammunition of the held weapon went down; reload and weapon change do not count):
        // event = ((shot counter * 256) + pitch + 90) * 8 + 3
        ammo = level.player getammocount(wn);
        shot = 0;
        if (wi == awi && ammo < lastammo && lastammo - ammo < 10)
            shot = lastammo - ammo;
        if (wi >= 28)
        {
            // a placed MG fires about 20 rounds a second: the rounds are counted by TIME while the button is held (one per pass of this loop lost shots whenever a pass took longer than 50 ms)
            shot = 0;
            if (level.player attackbuttonpressed())
            {
                mgnow = gettime();
                if (mgt == 0 || mgnow - mgt > 200)
                {
                    shot = 1;
                    mgt = mgnow;
                }
                else
                {
                    shot = int((mgnow - mgt) / 50);
                    if (shot > 6)
                        shot = 6;
                    mgt = mgt + shot * 50;
                }
            }
            else
                mgt = 0;
        }   // several rounds can fall between two samples of a fast weapon: the counter below carries all of them
        clip = -1;
        if (level.player getweaponslotweapon("primary") == wn)
            clip = level.player getweaponslotclipammo("primary");
        else if (level.player getweaponslotweapon("primaryb") == wn)
            clip = level.player getweaponslotclipammo("primaryb");
        if (!isdefined(clip))
            clip = -1;
        // reload: the moment of the reload key press while the magazine is not full (the clip only grows at the END of a reload, which looked late on the puppet)
        if (wi != awi)
            maxclip = clip;
        if (clip > maxclip)
            maxclip = clip;
        // reload: only when the game will really do it. The clip grows only at the END of a reload, so the key
        // press is used, but the weapon's own rule is respected: a bolt action rifle fed by stripper clips
        // (Lee Enfield: 10 in the magazine, 5 per reload) refuses a reload unless a whole clip fits, so the puppet
        // must not animate a reload the game rejected. rq = how many rounds one reload adds.
        rq = 1;
        if (wn == "enfield" || wn == "enfield_scope" || wn == "enfield_sniper")
            rq = 5;
        bp = level.player buttonpressed("r");   // buttonpressed takes KEY names (a single character is the key itself): R is the default reload key
        if (!isdefined(bp))
            bp = 0;
        rl = 0;
        if (bp && !lastbp && wi == awi && clip >= 0 && maxclip - clip >= rq && gettime() - lastrl >= 700)
        {
            rl = 1;
            lastrl = gettime();
        }
        // the magazine ran empty and the game reloads by itself (reserve left): show the reload a moment after the last shot
        if (wi == awi && lastclip > 0 && clip == 0 && ammo > 0)
            autorl = gettime() + 350;
        lastbp = bp;
        awi = wi;
        lastammo = ammo;
        lastclip = clip;
        if (rl && !shot && wi > 0)
        {
            level.coop_evc = level.coop_evc + 1;
            level.coop_evt = level.coop_evc * 8 + 4;
        }
        if (autorl > 0 && gettime() >= autorl)
        {
            autorl = 0;
            level.coop_evc = level.coop_evc + 1;
            level.coop_evt = level.coop_evc * 8 + 4;
        }
        if (shot && wi > 0)
        {
            level.coop_fc = (level.coop_fc + shot - 1) % 999 + 1;
            pb = int(an[0] + 90.5);
            if (pb < 0)
                pb = 0;
            if (pb > 180)
                pb = 180;
            level.coop_evt = (level.coop_fc * 256 + pb) * 8 + 3;
        }
        po = level.player.origin;
        st = 0;
        sn = level.player getstance();
        if (sn == "crouch")
            st = 1;
        else if (sn == "prone")
            st = 2;
        if (!level.player isonground() && st == 0)
            st = 3;
        // on a placed machine gun the player is not "on the ground" for the engine: that must not read as a jump
        if (st == 3 && isdefined(level.coop_mgon) && level.coop_mgon)
            st = 0;
        if (coop_player_link() > 0)
            st = 4;
        if (st <= 2 && level.player playerads() > 0.5)
            st = st + 8;
        // F8 (the bridge): go to the partner, 60 units beside him; alive and on foot only
        if (coop_pop_teleport() && !dead && coop_peer_seq() > 0 && (st % 8) != 4 && (!isdefined(level.coop_mgon) || !level.coop_mgon))
        {
            tpv = coop_peer_state();
            tp_dst = (tpv[0], tpv[1], tpv[2] + 8);
            tp_eye = (tpv[0], tpv[1], tpv[2] + 40);
            tp_offs = [];
            tp_offs[0] = (60, 0, 8);
            tp_offs[1] = (-60, 0, 8);
            tp_offs[2] = (0, 60, 8);
            tp_offs[3] = (0, -60, 8);
            for (ti = 0; ti < tp_offs.size; ti++)
            {
                cand = (tpv[0] + tp_offs[ti][0], tpv[1] + tp_offs[ti][1], tpv[2] + tp_offs[ti][2]);
                tr = bullettrace(tp_eye, (cand[0], cand[1], cand[2] + 32), false, level.player);
                if (tr["fraction"] >= 0.99)
                {
                    tp_dst = cand;
                    break;
                }
            }
            level.player setorigin(tp_dst);
        }
        hp = level.player.health;
        if (!isdefined(hp))
            hp = 500;
        mh = getcvarint("g_player_maxhealth");
        if (mh < 1)
            mh = 500;
        hp = int(hp * 100 / mh);
        if (hp < 0)
            hp = 0;
        if (hp > 100)
            hp = 100;
        // a failed mission (coop_mission_failed in _utility sets the request): the death event takes priority over the shot/melee events that this loop
        // writes (the mission failed while the player was firing at an ally: the plain write was overwritten in the same pass) and stays for 8 packets
        if (isdefined(level.coop_failreq))
        {
            level.coop_failreq = undefined;
            level.coop_evc = level.coop_evc + 1;
            level.coop_failevt = level.coop_evc * 8 + 5;
            level.coop_failhold = 8;
        }
        if (isdefined(level.coop_failhold) && level.coop_failhold > 0)
        {
            level.coop_evt = level.coop_failevt;
            level.coop_failhold = level.coop_failhold - 1;
        }
        coop_publish_state(po, an[1], st, level.coop_evt, wi, coop_player_parent(), hp);
        wait 0.05;
    }
}
"@
$net7Body = $net7Body -replace 'rx = getcvarfloat\("coop_px"\);', 'pv = coop_peer_state(); rx = pv[0];'
$net7Body = $net7Body -replace 'ry = getcvarfloat\("coop_py"\);', 'ry = pv[1];'
$net7Body = $net7Body -replace 'getcvarfloat\("coop_pyaw"\)', 'coop_peer_yaw()'
# the puppet's height comes from the PEER's own height (a trace from 48 above to 96 below it: the floor under him, also inside a building),
# not from a trace starting 512 above the LOCAL player, which hit the roof when the partner was inside a building
$net7Body = $net7Body -replace 'bulletTrace\(\(rx, ry, po\[2\] \+ 512\), \(rx, ry, po\[2\] - 1024\)', 'bulletTrace((rx, ry, pv[2] + 48), (rx, ry, pv[2] - 96)'
$net7Body = $net7Body -replace 'gz = po\[2\];', 'gz = pv[2];'
$net7Body = $net7Body -replace 'puppet moveTo\(\(rx, ry, gz\), 0\.1\);', "if ((coop_peer_stance() % 8) >= 3)`n                gz = pv[2];`n            if (!isdefined(puppet.coop_veh))`n                puppet moveTo((rx, ry, gz), 0.1);"
$net7Body = $net7Body -replace 'rotateTo\(\(0, coop_peer_yaw\(\), 0\)', 'rotateTo((coop_pose_pitch(), coop_peer_yaw(), 0)'
$net7Body = $net7Body -replace 'puppet rotateTo\(\(coop_pose_pitch\(\), coop_peer_yaw\(\), 0\), 0\.1\);', "if (!isdefined(puppet.coop_veh))`n            puppet rotateTo((coop_pose_pitch(), coop_peer_yaw(), 0), 0.1);"
# the console log is switched on by the profile (seta logfile "2" in config.cfg of the TEST profile) so that compile errors are logged too; a script may not set it then
$net7Body = $net7Body -replace 'setcvar\("logfile", "2"\);', ''
# animation by speed: the puppet runs (the stock drone run loop) while it moves faster than ~50 units/s, else the calm idle pose; the speed is the
# puppet's own displacement, so nothing extra goes over the network
$net7Body = $net7Body -replace 'puppet thread coop_pose\(\);', 'puppet thread coop_pose_move();'
# TEST of a second animation "bank": the engine refuses a dynamic animation tree of more than 32 nodes, counted per script that uses the tree.
# A second script file (maps/coop_anims2.gsc) with its own #using_animtree("coop_puppet") may have its own budget. Switch: coop_bank2_test "on".
if (-not $Bank2) {
$net7Body = $net7Body + @'

coop_p2_ready()
{
    return false;
}

coop_p2_len(id)
{
    return 1000;
}

coop_p2_set(id)
{
}

coop_p2_shot(stance)
{
    return false;
}

coop_p2_back(id, ms)
{
}

coop_fxbody()
{
    return self;
}
'@
}
if ($Bank2) {
# the second body: its own animation tree (coop_puppet2), shown instead of the main puppet for the pistol poses that do not fit the 32-node limit of the first tree
$net7Body = $net7Body -replace 'puppet thread coop_pose_move\(\);', ('puppet thread coop_pose_move();' + [Environment]::NewLine + '    puppet thread coop_p2_init();')
$net7Body = $net7Body + @'

coop_mg_release(t)
{
    // the map gun comes back to its place, our copy of it goes
    if (isdefined(t) && isdefined(t.coop_org))
    {
        t.origin = t.coop_org;
        t.coop_org = undefined;
    }
    if (isdefined(self.coop_mgg))
    {
        self.coop_mgg delete();
        self.coop_mgg = undefined;
    }
}

coop_mg_aim()
{
    // The engine does not let a script aim a placed machine gun nobody holds (a target entity is never taken: logged "target set 0"), and a gun in the
    // hands of the body came out turned the wrong way. So while the partner operates a placed machine gun on this PC the map gun is moved out of sight (the
    // game's own scripts do the same, maps/beltot.gsc) and a copy of it (a script_model, the same model) stands in its place and is turned to where the
    // partner aims: yaw from his view, pitch from his last shot
    t = undefined;
    srch = 0;
    for (;;)
    {
        wait 0.05;
        if (!isdefined(self))
            return;
        wid = coop_peer_weapon();
        if (wid < 28 || wid > 32)
        {
            if (isdefined(t))
            {
                self coop_mg_release(t);
                t = undefined;
                self.coop_mgpitch = 0;
            }
            continue;
        }
        if (isdefined(t))
        {
            if (isdefined(self.coop_mgg))
            {
                pit = 0;
                if (isdefined(self.coop_mgpitch))
                    pit = self.coop_mgpitch;
                if (pit > 35)
                    pit = 35;
                if (pit < -35)
                    pit = -35;
                self.coop_mgg.angles = (pit, coop_peer_yaw(), 0);
            }
            continue;
        }
        if (gettime() < srch)
            continue;
        srch = gettime() + 500;
        best = 140;
        a = getentarray("misc_mg42", "classname");
        b = getentarray("misc_turret", "classname");
        for (i = 0; i < b.size; i++)
            a[a.size] = b[i];
        for (i = 0; i < a.size; i++)
        {
            if (!isdefined(a[i]))
                continue;
            if (isdefined(a[i] getturretowner()))
                continue;
            d = distance(a[i].origin, self.origin);
            if (d < best)
            {
                best = d;
                t = a[i];
            }
        }
        if (!isdefined(t))
            continue;
        t.coop_org = t.origin;
        g = spawn("script_model", t.origin);
        g setmodel("xmodel/weapon_mg42");
        g.angles = (0, coop_peer_yaw(), 0);
        self.coop_mgg = g;
        self.coop_mgpitch = 0;
        t.origin = t.origin + (0, 0, -1000);
        coop_log("COOPMG the placed machine gun at " + int(best) + " units from the partner is replaced by a copy that follows his aim");
    }
}

coop_p2_mgweapon(b, want)
{
    // the machine gun in the hands of the second body (ids 9-12), taken off again for every other pose
    if (want && !isdefined(self.coop_mgm))
    {
        // the world model of the placed gun (the weapon item itself is not precached by this mod, getweaponmodel would give nothing): precached in coop_precache_weapons
        mdl = "xmodel/weapon_mg42";
        b attach(mdl, "tag_weapon_right");
        self.coop_mgm = mdl;
        coop_log("COOPMG machine gun model attached to the gunner body");
    }
    else if (!want && isdefined(self.coop_mgm))
    {
        b detach(self.coop_mgm, "tag_weapon_right");
        self.coop_mgm = undefined;
    }
}

coop_p2_init()
{
    self.coop_p2 = 0;
    self thread coop_mg_aim();
    wait 1;
    b = spawn("script_model", self.origin);
    if (!isdefined(b))
        return;
    b setmodel(self.model);
    b makeFakeAI();
    b setcontents(0);
    maps\coop_anims2::setup(b);
    b hide();
    self.coop_b = b;
    thread coop_p2_follow(self, b);
    coop_log("COOPANIM second body ready");
}

coop_p2_ready()
{
    return isdefined(self.coop_b);
}

coop_p2_len(id)
{
    return maps\coop_anims2::length(id);
}

coop_p2_follow(a, b)
{
    for (;;)
    {
        wait 0.05;
        if (!isdefined(a))
        {
            if (isdefined(b))
                b delete();
            return;
        }
        if (!isdefined(b))
            return;
        if (a.coop_p2 != 0)
        {
            b.origin = a.origin;
            b.angles = a.angles;
        }
    }
}

coop_fxbody()
{
    // the body that is on screen now: effects (muzzle flash) must come from ITS weapon
    if (isdefined(self.coop_b) && isdefined(self.coop_p2) && self.coop_p2 != 0)
        return self.coop_b;
    return self;
}

coop_p2_shot(stance)
{
    // a shot with a pistol while the second body is shown: its own shooting clip, then back to its idle
    if (!isdefined(self.coop_b) || !isdefined(self.coop_p2) || self.coop_p2 == 0)
        return false;
    c = 0;
    if (stance == 1 && (self.coop_p2 == 1 || self.coop_p2 == 6))
        c = 7;
    else if (stance == 0 && self.coop_p2 == 4)
        c = 8;
    else if (self.coop_p2 == 9)
        c = 10;
    else if (self.coop_p2 == 11)
        c = 12;
    if (c == 0)
        return false;
    // fast fire (a placed MG: 20 shots a second): the firing clip is restarted at most every 120 ms so that it can play, and ONE thread (not one per shot,
    // each of which restarted the idle clip over the firing one) brings the body back to its idle 250 ms after the LAST shot
    now = gettime();
    if (!isdefined(self.coop_p2_ls) || now - self.coop_p2_ls >= 120)
    {
        self.coop_p2_ls = now;
        maps\coop_anims2::play(self.coop_b, c);
    }
    self.coop_p2_until = now + 250;
    if (!isdefined(self.coop_p2_bk))
    {
        self.coop_p2_bk = 1;
        self thread coop_p2_shotback(self.coop_p2);
    }
    return true;
}

coop_p2_shotback(id)
{
    for (;;)
    {
        wait 0.05;
        if (!isdefined(self))
            return;
        if (gettime() >= self.coop_p2_until)
            break;
    }
    self.coop_p2_bk = undefined;
    self.coop_p2_ls = undefined;
    if (isdefined(self.coop_b) && isdefined(self.coop_p2) && self.coop_p2 == id)
        maps\coop_anims2::play(self.coop_b, id);
}

coop_p2_back(id, ms)
{
    // after ms milliseconds the second body returns to the idle (or the run) it was in, unless the state changed meanwhile
    cur = self.coop_p2;
    wait (ms / 1000);
    if (isdefined(self.coop_b) && isdefined(self.coop_p2) && (self.coop_p2 == cur || self.coop_p2 == 3 || self.coop_p2 == 5))
    {
        self.coop_p2 = id;
        maps\coop_anims2::play(self.coop_b, id);
    }
}

coop_p2_set(id)
{
    if (!isdefined(self.coop_b) || id == self.coop_p2)
        return;
    b = self.coop_b;
    if (id == 0)
    {
        self coop_p2_mgweapon(b, false);
        b hide();
        self show();
        self.coop_p2 = 0;
        return;
    }
    if (self.coop_p2 == 0)
    {
        // body, head and weapon of the main puppet as they are now
        b detachAll();
        b setmodel(self.model);
        self.coop_mgm = undefined;
        n = self getattachsize();
        for (i = 0; i < n; i++)
            b attach(self getattachmodelname(i), self getattachtagname(i));
        b.origin = self.origin;
        b.angles = self.angles;
        maps\coop_anims2::play(b, id);
        self hide();
        b show();
    }
    else
        maps\coop_anims2::play(b, id);
    self coop_p2_mgweapon(b, false);
    self.coop_p2 = id;
}
'@
}
$net7Body += @"

coop_pose_pitch()
{
    return 0;
}

coop_pose_move()
{
    self endon("death");
    wait 0.1;
    last = self.origin;
    cur = -1;
    nextrestart = 0;
    lastev = coop_peer_event();
    busyuntil = 0;
    lastrl_anim = 0;
    reloadfree = 0;
    lastdbg = 0;
    lastw = -1;
    lastpz = 0;
    lastun = 0;
    lastmg = 0;
    jdown = 0;
    zero = 0;
    vhid = 0;
    self.coop_veh = undefined;
    self.coop_wmodel = getweaponmodel("ppsh");
    while (isdefined(self))
    {
        pstv = coop_peer_stance() % 8;
        if (pstv == 4 && coop_peer_parent() > 0 && !isdefined(self.coop_veh))
        {
            if (!isdefined(self.coop_vwait) || gettime() > self.coop_vwait)
            {
                v = coop_find_vehicle(coop_peer_state());
                if (isdefined(v))
                    self coop_ride(v);
                else
                    self.coop_vwait = gettime() + 3000;
            }
        }
        else if ((pstv != 4 || coop_peer_parent() == 0) && isdefined(self.coop_veh) && !isdefined(self.coop_veh_lock))
        {
            self unlink();
            self.coop_veh = undefined;
            r = coop_ping(7002);
        }
        wid = coop_peer_weapon();
        if (wid == 0)
            zero = zero + 1;
        else
            zero = 0;
        if (wid != lastw && (wid != 0 || zero >= 8))
        {
            lastw = wid;
            if (isdefined(self.coop_wmodel) && self coop_is_attached(self.coop_wmodel))
                self detach(self.coop_wmodel, "tag_weapon_right");
            self.coop_wmodel = undefined;
            if (wid > 0 && wid <= 27)
            {
                mdl = getweaponmodel(level.coop_weps[wid - 1]);
                if (isdefined(mdl))
                {
                    if (!(self coop_is_attached(mdl)))
                        self attach(mdl, "tag_weapon_right");
                    self.coop_wmodel = mdl;
                }
            }
        }
        // (the debug pose selector coop_anim 10-35 is gone: every animation name this script mentions counts against the engine limit of the animation tree)
        ev = coop_peer_event();
        if (ev != lastev)
        {
            lastev = ev;
            ty = ev % 8;
            t = 0;
            fw = anglestoforward((0, self.angles[1], 0));
            if (ty == 1)
            {
                if (coop_p2_ready())
                {
                    if (lastw > 0 && lastw <= 32 && (level.coop_weps[lastw - 1] == "tt30" || level.coop_weps[lastw - 1] == "luger" || level.coop_weps[lastw - 1] == "colt" || level.coop_weps[lastw - 1] == "webley"))
                    {
                        self coop_p2_set(15);
                        t = coop_p2_len(15);
                    }
                    else
                    {
                        self coop_p2_set(14);
                        t = coop_p2_len(14);
                    }
                }
                else
                    t = 400;
            }
            else if (ty == 2)
            {
                if ((coop_peer_stance() % 8) == 2)
                    t = 900;
                else if ((coop_peer_stance() % 8) == 1)
                {
                    self setflaggedanimknobrestart("coop_pose", %crouch_grenade_throw, 1, 0.1, 1);
                    t = int(getanimlength(%crouch_grenade_throw) * 1000);
                }
                else
                {
                    self setflaggedanimknobrestart("coop_pose", %stand_grenade_throw, 1, 0.1, 1);
                    t = int(getanimlength(%stand_grenade_throw) * 1000);
                }
            }
            else if (ty == 3)
            {
                spitch = (int((ev - 3) / 8) % 256) - 90;
                swid = coop_peer_weapon();
                nofire = 0;
                seye = self.origin + (0, 0, 60);
                sfw = (1, 0, 0);
                sfc = int(int((ev - 3) / 8) / 256);
                if (!isdefined(self.coop_fc))
                    self.coop_fc = sfc - 1;
                nsh = (sfc - self.coop_fc + 999) % 999;
                self.coop_fc = sfc;
                if (nsh < 1 || nsh > 60)
                    nsh = 1;
                if (swid > 27)
                    self.coop_mgpitch = spitch;
                if (swid > 0)
                {
                    syaw = self.angles[1];
                    if (coop_peer_solo())
                    {
                        pan = level.player getplayerangles();
                        syaw = pan[1];
                    }
                    sfw = anglestoforward((spitch, syaw, 0));
                    seye = self.origin + (0, 0, 60);
                    if ((coop_peer_stance() % 8) == 1)
                        seye = self.origin + (0, 0, 40);
                    // the peer's bullets must never hit the local player: when the first thing on the line is the player, the bullet stops 80 units short of him
                    sst = seye + (sfw[0] * 30, sfw[1] * 30, sfw[2] * 30);
                    sen = seye + (sfw[0] * 3000, sfw[1] * 3000, sfw[2] * 3000);
                    shtr = bullettrace(sst, sen, true, self);
                    nofire = 0;
                    // geometry first (any distance, walls ignored): no bullet at all when the line passes within 130 units of the local player
                    ppo = level.player.origin;
                    pcn = (ppo[0], ppo[1], ppo[2] + 40);
                    prel = (pcn[0] - sst[0], pcn[1] - sst[1], pcn[2] - sst[2]);
                    ptt = prel[0] * sfw[0] + prel[1] * sfw[1] + prel[2] * sfw[2];
                    if (ptt > -60 && ptt < 3100)
                    {
                        pcl = (sst[0] + sfw[0] * ptt, sst[1] + sfw[1] * ptt, sst[2] + sfw[2] * ptt);
                        // 130 units for a rifle; a gun on the MG stand fires a fixed line, so 60 (the body of the local player) is enough: with 130 the bullets
                        // were switched off whenever the two players stood close together and the fire came in parts
                        nfr = 130;
                        if (swid > 27)
                            nfr = 60;
                        if (distance(pcl, pcn) < nfr)
                            nofire = 1;
                    }
                    if (isdefined(shtr["entity"]) && shtr["entity"] == level.player)
                    {
                        spos = shtr["position"];
                        if (distance(sst, spos) < 120)
                            nofire = 1;
                        else
                            sen = (spos[0] - sfw[0] * 80, spos[1] - sfw[1] * 80, spos[2] - sfw[2] * 80);
                    }
                    swpn = "bren";
                    if (swid > 0 && swid <= level.coop_weps.size && swid <= 27)
                        swpn = level.coop_weps[swid - 1];
                    for (k = 0; k < nsh && k < 6 && !nofire; k++)
                    {
                        magicbullet(swpn, sst, sen);
                        // a burst of many rounds is fired at once: waiting between them made the loop fall behind and the surplus was dropped
                        if (k + 1 < nsh && nsh <= 3)
                            wait 0.03;
                    }
                }
                // the gunner pose must be there with the FIRST shot: while the shots keep the loop busy the pose code below never runs
                if (swid >= 28 && swid <= 32 && coop_p2_ready() && (coop_peer_stance() % 8) != 4)
                {
                    if (swid == 29 || swid == 31 || (coop_peer_stance() % 8) == 2)
                        self coop_p2_set(11);
                    else
                        self coop_p2_set(9);
                }
                if (!isdefined(self.coop_shn))
                    self.coop_shn = 0;
                self.coop_shn = self.coop_shn + 1;
                bd = 0;
                if (isdefined(self.coop_p2))
                    bd = self.coop_p2;
                if (self.coop_shn % 40 == 1)
                    coop_log("COOPSHOT event " + self.coop_shn + " rounds " + nsh + " suppressed " + nofire + " weapon " + swid + " body " + bd);
                if (self coop_p2_shot(coop_peer_stance() % 8))
                    wait 0.0;
                else if ((coop_peer_stance() % 8) == 2)
                    self setflaggedanimknobrestart("coop_pose", %prone_shoot_straight, 1, 0.05, 1);
                else if ((coop_peer_stance() % 8) == 1)
                    self setflaggedanimknobrestart("coop_pose", %crouch_shoot_straight, 1, 0.05, 1);
                else
                    self setflaggedanimknobrestart("coop_pose", %stand_shoot_straight, 1, 0.05, 1);
                t = 160;
                if (swid > 0 && swid <= level.coop_weps.size)
                {
                    swn = level.coop_weps[swid - 1];
                    sfx = level.coop_fx_rifle;
                    // the gunner body (second body ids 9 / 11): neither its model nor the attached gun has a tag_flash (a missing tag is a script error), so the flash
                    // is placed in the air in front of the gun, along the line of fire
                    if (isdefined(self.coop_p2) && (self.coop_p2 == 9 || self.coop_p2 == 11))
                        {
                        fo = self.origin + (0, 0, 40);
                        if (isdefined(self.coop_mgg))
                            fo = self.coop_mgg.origin + (0, 0, 8);
                        playfx(sfx, (fo[0] + sfw[0] * 45, fo[1] + sfw[1] * 45, fo[2] + sfw[2] * 45), sfw);
                    }
                    else
                        playfxontag(sfx, self coop_fxbody(), "tag_flash");
                    if (swn == "mosin_nagant" || swn == "mosin_nagant_sniper" || swn == "kar98k" || swn == "kar98k_sniper" || swn == "enfield" || swn == "enfield_scope" || swn == "springfield")
                    {
                        // bolt action: the reload clip sped up stands in for working the bolt (placeholder until a real rechamber animation is found)
                        wait 0.3;
                        if ((coop_peer_stance() % 8) == 2)
                            t = 300;
                        else if ((coop_peer_stance() % 8) == 1)
                        {
                            self setflaggedanimknobrestart("coop_pose", %crouch_rechamber, 1, 0.1, 1);
                            t = int(getanimlength(%crouch_rechamber) * 1000);
                        }
                        else
                        {
                            self setflaggedanimknobrestart("coop_pose", %stand_rechamber, 1, 0.1, 1);
                            t = int(getanimlength(%stand_rechamber) * 1000);
                        }
                    }
                }
            }
            else if (ty == 4)
            {
                // the partner weapon decides the reload clip (this is a different thread than the pose code)
                ps = 0;
                if (lastw > 0 && lastw <= 32)
                {
                    pw = level.coop_weps[lastw - 1];
                    if (pw == "tt30" || pw == "luger" || pw == "colt" || pw == "webley")
                        ps = 1;
                }
                // spam guard: the peer's reload key can repeat faster than a clip lasts, and the game may refuse the
                // reload at all (Lee Enfield with 6..9 rounds, for instance). The animation must not restart on every
                // repeat: only once per 800 ms, and a rejected repeat must not even extend busyuntil.
                if (gettime() < reloadfree)
                {
                    // the reload clip that is playing has not finished yet: a new key press must not restart it.
                    // A fixed window is not enough - the Sten reload is longer than 800 ms, so a press at ~1/s
                    // restarted the clip in the middle (that is what the owner kept seeing). Wait for the clip.
                    wait 0.05;
                    continue;
                }
                // prone: no reload clip (the standing one would make the puppet get up); it stays in its prone pose
                if ((coop_peer_stance() % 8) == 1 && ps && coop_p2_ready())
                {
                    self coop_p2_set(3);
                    t = coop_p2_len(3);
                    self thread coop_p2_back(1, t);
                }
                else if ((coop_peer_stance() % 8) == 1)
                {
                    self setflaggedanimknobrestart("coop_pose", %reload_crouch_rifle, 1, 0.1, 1);
                    t = int(getanimlength(%reload_crouch_rifle) * 1000);
                }
                else if ((coop_peer_stance() % 8) != 2 && ps && coop_p2_ready())
                {
                    self coop_p2_set(5);
                    t = coop_p2_len(5);
                    self thread coop_p2_back(4, t);
                }
                else if ((coop_peer_stance() % 8) != 2)
                {
                    if (ps)
                        self setflaggedanimknobrestart("coop_pose", %pt_reload_stand_pistol, 1, 0.1, 1);
                    else
                        self setflaggedanimknobrestart("coop_pose", %reload_stand_rifle, 1, 0.1, 1);
                    t = int(getanimlength(%reload_stand_rifle) * 1000);
                }
                else
                    t = 300;
            }
            else if (ty == 5 && coop_p2_ready())
            {
                self coop_p2_set(13);
                t = 6000;
            }
            busyuntil = gettime() + t;
            if (ty == 4) reloadfree = busyuntil;   // the reload clip plays until then: a key press must not restart it
            cur = -1;
        }
        level.coop_puppet = self;
        level.coop_puppet_origin = self.origin;
        pd = 999;
        if (isdefined(level.player) && isdefined(level.player.origin))
        {
            po = level.player.origin;
            so = self.origin;
            if (abs(so[2] - po[2]) < 72)
                pd = distance((so[0], so[1], 0), (po[0], po[1], 0));
        }
        if (pd < 17)
            self.coop_near_hid = 1;
        else if (pd > 20)
            self.coop_near_hid = undefined;
        if (isdefined(level.coop_rhine_hide) || isdefined(self.coop_near_hid) || (coop_peer_stance() % 8) == 4)
        {
            self hide();
            if (isdefined(self.coop_b))
                self.coop_b hide();
            self.coop_was_hid = 1;
        }
        else if (isdefined(self.coop_was_hid))
        {
            self.coop_was_hid = undefined;
            if (isdefined(self.coop_p2) && self.coop_p2 != 0 && isdefined(self.coop_b))
                self.coop_b show();
            else
                self show();
        }
        if (gettime() < busyuntil)
        {
            wait 0.05;
            continue;
        }
        o = self.origin;
        d = distance((o[0], o[1], 0), (last[0], last[1], 0));
        last = o;
        rawst = coop_peer_stance();
        ads = 0;
        if (rawst >= 8)
        {
            ads = 1;
            st = rawst - 8;
        }
        else
            st = rawst;
        mv = 0;
        thr = 12;
        if (st == 2)
            thr = 3;
        if (d > thr && !isdefined(self.coop_veh))
            mv = 1;
        key = (st * 2 + mv) * 2 + ads;
        // no weapon in the partner's hands (his weapon id stays 0): the unarmed idle and run clips instead of the rifle-ready pose
        un = 0;
        if (lastw == 0)
            un = 1;
        // pistols hold a different pose in every stance: idle, run, crouch, prone, crawl and the reload are all
        // separate clips in the game, so the puppet has to use them instead of the rifle set
        ps = 0;
        if (lastw > 0 && lastw <= 32)
        {
            pw = level.coop_weps[lastw - 1];
            if (pw == "tt30" || pw == "luger" || pw == "colt" || pw == "webley")
                ps = 1;
        }
        // a mounted machine gun (weapon ids 28-32): the gunner pose, prone for the prone gun, standing for the others
        mgm = 0;
        if (lastw >= 28 && lastw <= 32 && coop_p2_ready() && st != 4)
            mgm = 1;
        now = gettime();
        pvj = coop_peer_state();
        dz = pvj[2] - lastpz;
        if (st == 3 && cur >= 6 && cur <= 7 && !jdown && dz < -3)
        {
            // the partner started to fall: the landing part of a jump
            self setflaggedanimknobrestart("coop_pose", %jump_down_56, 1, 0.15, 1.2);
            jdown = 1;
        }
        lastpz = pvj[2];
        if (key != cur || now >= nextrestart || un != lastun || mgm != lastmg)
        {
            lastun = un;
            lastmg = mgm;
            t = 600000;
            p2w = 0;
            if (mgm)
            {
                if (st == 2 || lastw == 29 || lastw == 31)
                    p2w = 11;
                else
                    p2w = 9;
            }
            else if (st == 3)
            {
                // airborne: a rising partner gets the leap clip (sped up), one that is already falling gets the jump-down clip
                jdown = 0;
                if (dz < -2)
                {
                    self setflaggedanimknobrestart("coop_pose", %jump_down_56, 1, 0.15, 1.2);
                    jdown = 1;
                }
                else
                    self setflaggedanimknobrestart("coop_pose", %jump_across_100, 1, 0.1, 1.5);
            }
            else if (st == 2)
            {
                if (mv)
                    self setflaggedanimknobrestart("coop_pose", %prone_crawl, 1, 0.2, 1);
                else if (un)
                    self setflaggedanimknobrestart("coop_pose", %wounded_crawlidle, 1, 0.2, 1);
                else
                    self setflaggedanimknobrestart("coop_pose", %prone_aim_idle, 1, 0.2, 1);
            }
            else if (st == 1)
            {
                if (un && mv)
                {
                    self setflaggedanimknobrestart("coop_pose", %crouchwalk_loop, 1, 0.2, 1);
                    t = int(getanimlength(%crouchwalk_loop) * 1000);
                }
                else if (un)
                    self setflaggedanimknobrestart("coop_pose", %unarmed_crouch_idle1, 1, 0.2, 1);
                else if (ps && coop_p2_ready() && mv)
                {
                    p2w = 6;
                    t = coop_p2_len(6);
                }
                else if (ps && coop_p2_ready())
                    p2w = 1;
                else if (ads)
                    self setflaggedanimknobrestart("coop_pose", %crouch_aim_straight, 1, 0.2, 1);
                else
                    self setflaggedanimknobrestart("coop_pose", %crouch_shoot_straight, 1, 0.2, 1);
            }
            else if (st == 4)
                self setflaggedanimknobrestart("coop_pose", %stand_alert_2, 1, 0.2, 1);
            else if (mv)
            {
                if (un)
                {
                    self setflaggedanimknobrestart("coop_pose", %unarmed_run_russian, 1, 0.2, 1);
                    t = int(getanimlength(%unarmed_run_russian) * 1000);
                }
                else if (ps)
                {
                    self setflaggedanimknobrestart("coop_pose", %combat_run_fast_pistol, 1, 0.2, 1);
                    t = int(getanimlength(%combat_run_fast_pistol) * 1000);
                }
                else
                {
                    self setflaggedanimknobrestart("coop_pose", %drone_run_forward_1, 1, 0.2, 1);
                    t = int(getanimlength(%drone_run_forward_1) * 1000);
                }
            }
            else if (un)
                self setflaggedanimknobrestart("coop_pose", %standunarmed_idle_loop, 1, 0.2, 1);
            else if (ps && coop_p2_ready())
                p2w = 4;
            else if (ps)
                self setflaggedanimknobrestart("coop_pose", %pt_stand_alert_pistol, 1, 0.2, 1);
            else if (ads)
                self setflaggedanimknobrestart("coop_pose", %stand_aim_straight, 1, 0.2, 1);
            else
                self setflaggedanimknobrestart("coop_pose", %stand_alert_2, 1, 0.2, 1);
            self coop_p2_set(p2w);
            cur = key;
            nextrestart = now + t;
        }
        if (st == 3)
            wait 0.08;
        else
            wait 0.25;
    }
}
"@
$net7Body += @"

coop_find_vehicle(org)
{
    pn = coop_peer_parent();
    if (pn > 0)
    {
        // the peer's parent is known by its entity number: look for exactly that entity among every kind of mover/model/vehicle
        // (a ride rig or a cut-scene mover is a script_model/script_origin, not a script_vehicle); never fall back to another one
        cls = [];
        cls[0] = "script_vehicle";
        cls[1] = "script_model";
        cls[2] = "script_origin";
        cls[3] = "script_brushmodel";
        for (ci = 0; ci < cls.size; ci++)
        {
            g = getentarray(cls[ci], "classname");
            for (i = 0; i < g.size; i++)
            {
                if (g[i] getentitynumber() == pn)
                    return g[i];
            }
        }
        return;
    }
    g = getentarray("script_vehicle", "classname");
    best = undefined;
    bd = 700;
    for (i = 0; i < g.size; i++)
    {
        d = distance(g[i].origin, org);
        if (d < bd)
        {
            bd = d;
            best = g[i];
        }
    }
    return best;
}

coop_ride(v)
{
    // the place to take is where the PEER really is (his reported position), not where the puppet currently stands: on a landing boat the
    // puppet's own spawn point comes from a ground trace and can be on the sea bed
    P = coop_peer_state();
    vo0 = v.origin;
    d = P - vo0;
    fw = anglestoforward(v.angles);
    rt = anglestoright(v.angles);
    up = anglestoup(v.angles);
    a = vectordot(d, fw);
    b = vectordot(d, rt);
    c = vectordot(d, up);
    bestk = -1;
    beste = 1000000;
    for (k = 0; k < 4; k++)
    {
        sx = 1;
        sy = 1;
        if (k == 1 || k == 3)
            sy = -1;
        if (k >= 2)
            sx = -1;
        self linkto(v, "", (a * sx, b * sy, c), (0, 0, 0));
        wait 0.1;
        want = P + (v.origin - vo0);
        e = distance(self.origin, want);
        if (e < beste)
        {
            beste = e;
            bestk = k;
        }
        self unlink();
    }
    r = coop_ping(8000 + bestk * 10 + int(beste / 10));
    if (bestk < 0 || beste > 120)
    {
        self.coop_vwait = gettime() + 5000;
        return;
    }
    sx = 1;
    sy = 1;
    if (bestk == 1 || bestk == 3)
        sy = -1;
    if (bestk >= 2)
        sx = -1;
    // own place: the owner's screenshot showed the puppet overlapping a seated soldier; pulled toward the centre line (the aisle). A shift
    // backwards put it behind the stern of the short landing boat (owner); the owner then asked for a little forward along the facing direction (+40)
    a2 = a + 40;
    b2 = b * 0.2;
    self.coop_veh = v;
    self linkto(v, "", (a2 * sx, b2 * sy, c), (0, 0, 0));
    wait 0.3;
    // diagnostics for tuning (bridge log): distance puppet-player, then the three offsets (+20000 keeps them positive)
    r = coop_ping(9000 + int(distance(self.origin, level.player.origin)));
    r = coop_ping(20000 + int(a2 * sx));
    r = coop_ping(20000 + int(b2 * sy));
    r = coop_ping(20000 + int(c));
}

coop_local_offset(veh, world)
{
    d = world - veh.origin;
    fw = anglestoforward(veh.angles);
    rt = anglestoright(veh.angles);
    up = anglestoup(veh.angles);
    return (vectordot(d, fw), 0 - vectordot(d, rt), vectordot(d, up));
}

coop_char_kind()
{
    m = getcvar("mapname");
    if (m == "duhoc_assault" || m == "duhoc_defend" || m == "hill400_assault" || m == "hill400_defend" || m == "silotown_assault" || m == "bergstein" || m == "rhine" || m == "newvillers")
        return "american";
    if (m == "beltot" || m == "breakout" || m == "crossroads")
        return "british_n";
    if (m == "libya" || m == "elalamein" || m == "eldaba" || m == "toujane" || m == "toujane_ride" || m == "matmata" || m == "88ridge" || m == "decoytown" || m == "decoytrenches")
        return "british_a";
    return "russian";
}

coop_precache_character()
{
    precacheShader("objective_friendly");
    precacheShader("hud_grenadeicon");
    precacheShader("coop_grenadeptr_00");
    precacheShader("coop_grenadeptr_01");
    precacheShader("coop_grenadeptr_02");
    precacheShader("coop_grenadeptr_03");
    precacheShader("coop_grenadeptr_04");
    precacheShader("coop_grenadeptr_05");
    precacheShader("coop_grenadeptr_06");
    precacheShader("coop_grenadeptr_07");
    k = coop_char_kind();
    if (k == "american")
        character\american_ranger_normandy::precache();
    else if (k == "british_n")
        character\british_infantry_normandy::precache();
    else if (k == "british_a")
        character\british_infantry_africa::precache();
    else
        character\russian_winter_trench_volskey::precache();
}

coop_dress(p)
{
    k = coop_char_kind();
    if (k == "american")
        p character\american_ranger_normandy::main();
    else if (k == "british_n")
        p character\british_infantry_normandy::main();
    else if (k == "british_a")
        p character\british_infantry_africa::main();
    else
        p character\russian_winter_trench_volskey::main();
}

coop_is_attached(model)
{
    n = self getattachsize();
    for (i = 0; i < n; i++)
    {
        if (self getattachmodelname(i) == model && self getattachtagname(i) == "tag_weapon_right")
            return true;
    }
    return false;
}

coop_precache_weapons()
{
    precacheString(&"COOP_PARTNER");
    precacheString(&"COOP_WAITING");
    gk = coop_char_kind();
    if (gk == "british_a" || gk == "british_n")
        precacheItem("mk1britishfrag");
    else if (gk == "russian")
        precacheItem("rgd-33russianfrag");
    else
        precacheItem("fraggrenade");
    precacheItem("potato");
    precacheItem("stielhandgranate");
    level.coop_fx_rifle = loadfx("fx/muzzleflashes/rifleflash");
    if (getcvar("mapname") == "libya" || getcvar("mapname") == "88ridge" || getcvar("mapname") == "tankhunt")
    {
        // The real tank effects. The impact one is chosen per mission, exactly as the game's own *_fx.gsc
        // files do: tank_impact_libya on libya and on 88ridge (ridge88_fx.gsc), tank_impact_dirt on
        // duhoc_assault, tank_impact_night on the night maps. A generic dirt impact everywhere looked grey
        // where the host's shell kicks up yellow sand.
        level.coop_fx_tankflash = loadfx("fx/muzzleflashes/cruisader_flash");
        level.coop_fx_tankdust = loadfx("fx/dust/tank_dust_blowback_libya");
        level.coop_fx_tankdist = loadfx("fx/distortion/distortion_tank_muzzleflash");
        // the engine of the partner's tank (the game's own crusader aliases, looping: idle / moving) and the dust of its tracks
        level.coop_tank_snd = [];
        level.coop_tank_snd[0] = "crusader_idle_high";
        level.coop_tank_snd[1] = "crusader_engine_high";
        if (getcvar("mapname") == "libya" || getcvar("mapname") == "88ridge" || getcvar("mapname") == "ridge88")
            level.coop_fx_tread = loadfx("fx/dust/tread_dust_libya");
        else
            level.coop_fx_tread = loadfx("fx/dust/tread_dust_brown");
        if (getcvar("mapname") == "libya" || getcvar("mapname") == "88ridge" || getcvar("mapname") == "ridge88")
            level.coop_fx_tankhit = loadfx("fx/explosions/tank_impact_libya");
        else if (getcvar("mapname") == "decoytown" || getcvar("mapname") == "decoytrenches")
            level.coop_fx_tankhit = loadfx("fx/explosions/tank_impact_night");
        else
            level.coop_fx_tankhit = loadfx("fx/explosions/tank_impact_dirt");
    }
    if (getcvar("mapname") == "libya" || getcvar("mapname") == "88ridge")
        precacheModel("xmodel/vehicle_crusader2_static");
    if (getcvar("mapname") != "duhoc_assault")
    {
        level.coop_fx_boom = loadfx("fx/explosions/grenadeExp_dirt");
        level.coop_fx_boom_hard = loadfx("fx/explosions/grenadeExp_blacktop");   // the real grenade picks its effect by the surface: asphalt is smaller than the dirt cloud
        // the effect the real smoke grenade plays (projExplosionEffect of weapons/sp/smoke_grenade_*): one per nationality, only the one that is needed
        if (gk == "british_a" || gk == "british_n")
            level.coop_fx_smoke = loadfx("fx/props/brit_smoke_grenade");
        else
            level.coop_fx_smoke = loadfx("fx/props/american_smoke_grenade");
        // the darker body of the smoke (gfx_dark_smoke_atlas): the owner found the cloud too light with the props effect alone
        level.coop_fx_smoke2 = loadfx("fx/explosions/smoke_grenade");
    }
    if (gk == "british_a" || gk == "british_n")
        precacheItem("smoke_grenade_british");
    else if (gk == "russian")
        precacheItem("smoke_grenade_russian");
    else
        precacheItem("smoke_grenade_american");
    // the flying copy of the partner's smoke grenade uses the model of the real thrown one (the weapon model kept spinning after the landing)
    precacheModel("xmodel/projectile_us_smoke_grenade");
    // ONE flash effect only: a level has a small, fixed number of effect slots (duhoc_assault ran out of them with three: "G_FindConfigstringIndex: overflow")
    level.coop_weps = [];
    level.coop_weps[0] = "mosin_nagant";
    level.coop_weps[1] = "mosin_nagant_sniper";
    level.coop_weps[2] = "ppsh";
    level.coop_weps[3] = "pps42";
    level.coop_weps[4] = "tt30";
    level.coop_weps[5] = "svt40";
    level.coop_weps[6] = "kar98k";
    level.coop_weps[7] = "mp40";
    level.coop_weps[8] = "mp44";
    level.coop_weps[9] = "g43";
    level.coop_weps[10] = "luger";
    level.coop_weps[11] = "colt";
    level.coop_weps[12] = "m1garand";
    level.coop_weps[13] = "thompson";
    level.coop_weps[14] = "m1carbine";
    level.coop_weps[15] = "bar";
    level.coop_weps[16] = "bren";
    level.coop_weps[17] = "enfield";
    level.coop_weps[18] = "enfield_scope";
    level.coop_weps[19] = "g43_sniper";
    level.coop_weps[20] = "kar98k_sniper";
    level.coop_weps[21] = "panzerfaust";
    level.coop_weps[22] = "panzerschreck";
    level.coop_weps[23] = "springfield";
    level.coop_weps[24] = "sten";
    level.coop_weps[25] = "thompson_latewar";
    level.coop_weps[26] = "webley";
    // mounted machine guns (ids 28-32): only recognised, never precached here (a level with such a turret precaches them); the puppet shoots them with the bren
    level.coop_weps[27] = "mg42_bipod_stand";
    level.coop_weps[28] = "mg42_bipod_duck";
    level.coop_weps[29] = "mg42_bipod_prone";
    level.coop_weps[30] = "30cal_stand";
    level.coop_weps[31] = "30cal_prone";
    for (i = 0; i < 27; i++)
        precacheItem(level.coop_weps[i]);
    precacheModel("xmodel/weapon_mg42");
}

coop_weapon_id(name)
{
    for (i = 0; i < level.coop_weps.size; i++)
    {
        if (level.coop_weps[i] == name)
            return i + 1;
    }
    return 0;
}

coop_mounted_mg()
{
    // 1 while the local player operates a placed machine gun: getcurrentweapon() keeps returning the weapon he carried, so the turret entities are asked
    // (misc_mg42 / misc_turret, getturretowner()); checked five times a second, the turret list is refreshed every 4 seconds
    if (isdefined(level.coop_mgnext) && gettime() < level.coop_mgnext)
        return level.coop_mgon;
    level.coop_mgnext = gettime() + 200;
    if (!isdefined(level.coop_mgref) || gettime() >= level.coop_mgref)
    {
        level.coop_mgref = gettime() + 4000;
        level.coop_mglist = [];
        a = getentarray("misc_mg42", "classname");
        for (i = 0; i < a.size; i++)
            level.coop_mglist[level.coop_mglist.size] = a[i];
        a = getentarray("misc_turret", "classname");
        for (i = 0; i < a.size; i++)
            level.coop_mglist[level.coop_mglist.size] = a[i];
    }
    level.coop_mgon = 0;
    for (i = 0; i < level.coop_mglist.size; i++)
    {
        t = level.coop_mglist[i];
        if (!isdefined(t))
            continue;
        o = t getturretowner();
        if (isdefined(o) && o == level.player)
        {
            level.coop_mgon = 1;
            break;
        }
    }
    return level.coop_mgon;
}
"@
# the puppet shows the weapon the peer really holds (table above; precached at level start)
$net7Body = $net7Body -replace 'precacheItem\("ppsh"\);', ('precacheItem("ppsh");' + [Environment]::NewLine + '    coop_precache_weapons();')
$net7Body += @"

coop_flag_sync()
{
    // Mission flags (sending is on unless the console variable coop_flags is "off"; receiving is always on): (level.flag[name], set by flag_set in maps/_utility.gsc,
    // which this mod patches to call coop_flag_local) are mirrored to the partner. This thread sets the flags the partner reported.
    // A flag that was cleared locally after being set is a toggle: never set from outside.
    while (!isdefined(level.player))
        wait 0.1;
    if (!isdefined(level.coop_flr))
        level.coop_flr = [];
    if (!isdefined(level.coop_flbad))
        level.coop_flbad = [];
    if (!isdefined(level.coop_flwarn))
        level.coop_flwarn = [];
    if (!isdefined(level.coop_flwait))
        level.coop_flwait = [];
    pend = [];
    pendt = [];
    for (;;)
    {
        wait 0.25;
        // receiving is always on: flags only arrive when the partner sends them (coop_flags "off" there stops the sending)
        n = coop_pop_flag();
        while (n != "")
        {
            if (n == "coop_missionfailed")
            {
                // the partner failed the mission (not died): the death event that comes with it shows the fail screen here instead of killing this player
                level.coop_remote_fail = gettime();
            }
            else if (n == "entered trench" || n == "started charge")
            {
                // the trench sequence spawns the allies of the partner's area: a world that plays it while its own player is elsewhere crashes
                // ("not on a friendly chain"): these flags are set only by this player's own entry
                coop_dbg("COOPTRG flag " + n + " ignored (own entry only)");
            }
            else if (!coop_trigger_fire(n))
            {
                pend[pend.size] = n;
                pendt[pendt.size] = gettime();
            }
            n = coop_pop_flag();
        }
        np = [];
        npt = [];
        for (j = 0; j < pend.size; j++)
        {
            pn = pend[j];
            keep = 0;
            if (isdefined(level.flag) && isdefined(level.flag[pn]) && !isdefined(level.coop_flbad[pn]))
            {
                if (!level.flag[pn])
                {
                    // like the triggers: the world of a player who is far from the partner must not run ahead of him; the flag waits (10 min at most)
                    if (distance(coop_peer_state(), level.player.origin) > 1500 && gettime() - pendt[j] < 600000)
                    {
                        keep = 1;
                        // said once per flag: this hold used to be silent (a flag that did not take effect looked lost)
                        if (!isdefined(level.coop_flwait[pn]))
                        {
                            level.coop_flwait[pn] = 1;
                            coop_dbg("COOPTRG flag " + pn + " waits (this player is far from the partner; it is set when he comes within 1500 units)");
                        }
                    }
                    else
                    {
                        level.coop_flr[pn] = 1;
                        level.flag[pn] = true;
                        level notify(pn);
                        coop_flag_applied(pn);
                    }
                }
                else
                    coop_dbg("COOPTRG flag " + pn + " already set here: nothing to do");
            }
            else if (gettime() - pendt[j] < 600000)
            {
                keep = 1;
                // a received flag that this level does not declare (an unknown name, or declared later): say so once, it used to vanish without a line
                if (gettime() - pendt[j] > 5000 && !isdefined(level.coop_flwarn[pn]))
                {
                    level.coop_flwarn[pn] = 1;
                    coop_dbg("COOPTRG flag " + pn + " unknown here (no such flag in this level yet; kept for 10 minutes)");
                }
            }
            else
                coop_dbg("COOPTRG flag " + pn + " dropped: this level never declared it in 10 minutes");
            if (keep)
            {
                np[np.size] = pn;
                npt[npt.size] = pendt[j];
            }
        }
        pend = np;
        pendt = npt;
    }
}

coop_trigger_watch()
{
    // Trigger mirror (experiment, opt-in: console variable coop_triggers "on" on BOTH PCs; coop_debug 1 only logs "COOPTRG" lines).
    // Every trigger of the level gets a waiting thread. When the LOCAL PLAYER fires one, its key (class + origin) travels to the partner through
    // the flag channel, and the partner's script fires the trigger with the same key (trig notify("trigger", player)): its objectives, scenes and
    // spawns then advance too. A trigger fired this way is not sent back.
    dbg = 0;
    if (getcvarint("coop_debug") == 1)
        dbg = 1;
    mir = 0;
    if (getcvar("coop_triggers") == "on")
        mir = 1;
    if (!dbg && !mir)
        return;
    while (!isdefined(level.player))
        wait 0.1;
    wait 2;
    cls = [];
    cls[0] = "trigger_multiple";
    cls[1] = "trigger_once";
    cls[2] = "trigger_use";
    cls[3] = "trigger_radius";
    cls[4] = "trigger_lookat";
    cls[5] = "trigger_damage";
    cls[6] = "trigger_use_touch";
    cc = [];
    cc[0] = "m";
    cc[1] = "o";
    cc[2] = "u";
    cc[3] = "r";
    cc[4] = "l";
    cc[5] = "d";
    cc[6] = "t";
    level.coop_trig = [];
    level.coop_trigk = [];
    level.coop_trigb = [];
    // triggers whose effect shuts the partner out (the lid of the pipe in trainyard closes behind the player and the NPC that closes it is unloaded):
    // such a key is NEVER fired from the partner's message: the lid closes on this PC only when its own player fires the trigger (walks in)
    level.coop_gate = [];
    level.coop_gate[0] = "TRG_mtrigger_inpipe";
    level.coop_gate[1] = "TRG_mtrigger_trench";
    // downtown_sniper: these scenes use level.soldier1 / level.volsky / level.soldier4, actors that exist only after the local player has been to their spawners;
    // fired from the partner's message they ran on undefined actors (52000 script errors on the second PC, the objective loop never ended)
    level.coop_gate[2] = "TRG_mtrigger_floorclear";
    level.coop_gate[3] = "TRG_mhelmet_moment";
    // triggers that spawn or steer FRIENDLY actors (friendly chains, waves, floods): mirrored, they spawn the allies of the PARTNER's area in this PC's world,
    // and the engine stops with "Sentient actor_ally_... is following the sentient player ... that is not on a friendly chain" (guest crash in trainyard 22:42:10).
    // Such a trigger (by targetname) is neither sent nor fired.
    level.coop_deny = [];
    level.coop_deny[0] = "friendly_wave";
    level.coop_deny[1] = "flood_spawner";
    level.coop_deny[2] = "trigger_friendlyvolume";
    level.coop_deny[3] = "friendly_forcetrigger";
    level.coop_deny[4] = "new_friendlies";
    level.coop_deny[5] = "friendly_spawn";
    level.coop_deny[6] = "escortchain";
    level.coop_deny[7] = "delayed_spawner";
    level.coop_deny[8] = "drone_allies";
    level.coop_deny[9] = "flood_and_secure";
    n = 0;
    for (c = 0; c < cls.size; c++)
    {
        a = getentarray(cls[c], "classname");
        for (i = 0; i < a.size; i++)
        {
            o = a[i].origin;
            nm = "";
            if (isdefined(a[i].targetname))
                nm = a[i].targetname;
            // point triggers (radius) are named by their origin; brush triggers have the origin 0 0 0 (every one would get the same key),
            // so they are named by their targetname; a brush trigger without a targetname cannot be named and is not mirrored
            // (several brush triggers can share an origin such as 0 0 -10000, so a brush trigger is named by its targetname when it has one)
            key = "";
            hasorg = 0;
            if (o[0] != 0 || o[1] != 0 || o[2] != 0)
                hasorg = 1;
            if (c == 3 && hasorg)
                key = "TRG_" + cc[c] + coop_trig_num(o[0]) + "_" + coop_trig_num(o[1]) + "_" + coop_trig_num(o[2]);
            else if (nm != "")
                key = "TRG_" + cc[c] + nm;
            else if (hasorg)
                key = "TRG_" + cc[c] + coop_trig_num(o[0]) + "_" + coop_trig_num(o[1]) + "_" + coop_trig_num(o[2]);
            // several triggers share a targetname (26 "objective_hint" triggers in one level): the n-th one with the same key gets "_n"
            // (the entity order of a level is the same on both PCs)
            if (key != "")
            {
                same = 0;
                for (q = 0; q < n; q++)
                {
                    if (level.coop_trigb[q] == key)
                        same++;
                }
                level.coop_trigb[n] = key;
                if (same > 0)
                    key = key + "_" + (same + 1);
            }
            else
                level.coop_trigb[n] = "";
            for (d = 0; d < level.coop_deny.size; d++)
            {
                if (nm == level.coop_deny[d])
                    key = "";
            }
            level.coop_trig[n] = a[i];
            level.coop_trigk[n] = key;
            thread coop_trigger_one(a[i], key, dbg, mir, cls[c], nm);
            n++;
        }
    }
    coop_dbg("COOPTRG watching " + n + " triggers, mirror " + mir);
    thread coop_enemy_count();
}

coop_enemy_count()
{
    // the number of living actors of each side every 10 s (coop_debug 1): the two PCs' logs show how far their worlds differ
    for (;;)
    {
        wait 10;
        ax = getaiarray("axis");
        al = getaiarray("allies");
        coop_dbg("COOPEN axis " + ax.size + " allies " + al.size);
    }
}

coop_trig_num(v)
{
    k = int(v);
    if (k < 0)
        return "n" + (0 - k);
    return "" + k;
}

coop_trigger_one(trig, key, dbg, mir, cn, nm)
{
    trig endon("death");
    for (;;)
    {
        trig waittill("trigger", who);
        isme = 0;
        if (isdefined(who) && isdefined(level.player) && who == level.player)
            isme = 1;
        echo = 0;
        if (isdefined(trig.coop_rt) && gettime() - trig.coop_rt < 1500)
            echo = 1;
        if (!isme && !echo)
            continue;
        // only the FIRST firing of a trigger is mirrored: zone checks that fire every second (indoors / outdoors) stay local, scene starts happen once.
        // (the stock script may delete the trigger right after it fires: nothing below reads a field of the trigger except the one we set first)
        first = 1;
        if (isdefined(trig) && isdefined(trig.coop_done))
            first = 0;
        if (isdefined(trig))
            trig.coop_done = 1;
        if (mir && isme && !echo && first && key != "")
            coop_send_flag(key);
        if (dbg && first)
        {
            if (nm == "")
                nm = "-";
            coop_dbg("COOPTRG " + key + " " + cn + " name=" + nm + " player=" + isme + " remote=" + echo + " t=" + gettime());
        }
        return;
    }
}

coop_trigger_wait_near(trig, key)
{
    // up to 10 minutes; dropped when the local player fires the trigger himself
    for (n = 0; n < 1200; n++)
    {
        if (!isdefined(trig))
            return;
        if (isdefined(trig.coop_done))
            return;
        if (distance(coop_peer_state(), level.player.origin) <= 1500)
        {
            trig.coop_rt = gettime();
            trig notify("trigger", level.player);
            coop_dbg("COOPTRG released " + key + ": this player came near the partner, fired");
            return;
        }
        wait 0.5;
    }
}

coop_trigger_gated(trig, key)
{
    // up to 10 minutes: the key is dropped as soon as the local player has fired the trigger himself (it is never fired from the partner's message)
    for (n = 0; n < 1200; n++)
    {
        if (!isdefined(trig))
            return;
        if (isdefined(trig.coop_done))
        {
            coop_dbg("COOPTRG released " + key + ": fired here by this player");
            return;
        }
        // (no release by distance: the pipe of trainyard starts right beside the spawn, so "near the partner" is also "outside the pipe" - the lid must close
        // for this PC only when its own player walks in)
        wait 0.5;
    }
}

coop_trigger_refire(trig, key)
{
    // opt-in (coop_trig_retry "on"): the script of this PC may not have been waiting for the trigger yet when it was fired (a notify is not kept),
    // so it is fired once more after 3 s
    wait 3;
    if (isdefined(trig))
    {
        trig.coop_rt = gettime();
        trig notify("trigger", level.player);
        coop_dbg("COOPTRG refire " + key);
    }
}

coop_enemysync_trigger(trig, key)
{
    // coop_enemysync (default on, "off" in the profile switches it off): a trigger that spawns ENEMIES only (every spawner it reaches is axis, none is allied) is
    // fired at once from the partner's message, also when this PC's player is far from the partner: the enemies of the partner's area then exist on this PC
    // too (their deaths are mirrored by the kill events). Triggers that spawn allies keep the distance rule (friendly chains: see coop_deny).
    // The spawners are found by the CLASS of the entities the trigger targets (actor_axis_* / actor_ally_*; getspawnerarray().team was not set on them),
    // following a chain of triggers two steps deep.
    if (getcvar("coop_enemysync") == "off")
        return 0;
    if (!isdefined(trig))
        return 0;
    if (!isdefined(trig.target))
    {
        coop_dbg("COOPTRG " + key + " not enemy-only: the trigger has no target (it only starts a script or sets a flag)");
        return 0;
    }
    r = coop_enemy_targets(trig.target, 0);
    if (r[0] > 0 && r[1] == 0)
    {
        coop_dbg("COOPTRG " + key + " spawns " + r[0] + " enemy spawners only: fired at once (coop_enemysync)");
        return 1;
    }
    coop_dbg("COOPTRG " + key + " not enemy-only: target " + trig.target + ", axis spawners " + r[0] + " allied " + r[1] + ", entities " + r[2] + ", first class " + r[3]);
    return 0;
}

coop_enemy_targets(name, depth)
{
    // [0] axis spawners, [1] allied spawners, [2] entities found, [3] the class of the first one
    r = [];
    r[0] = 0;
    r[1] = 0;
    r[2] = 0;
    r[3] = "-";
    e = getentarray(name, "targetname");
    r[2] = e.size;
    for (k = 0; k < e.size; k++)
    {
        if (!isdefined(e[k]) || !isdefined(e[k].classname))
            continue;
        cn = e[k].classname;
        if (k == 0)
            r[3] = cn;
        if (issubstr(cn, "actor_axis"))
            r[0] = r[0] + 1;
        else if (issubstr(cn, "actor_ally"))
            r[1] = r[1] + 1;
        else if (depth < 2 && isdefined(e[k].target) && issubstr(cn, "trigger"))
        {
            q = coop_enemy_targets(e[k].target, depth + 1);
            r[0] = r[0] + q[0];
            r[1] = r[1] + q[1];
            r[2] = r[2] + q[2];
        }
    }
    return r;
}

coop_trigger_fire(key)
{
    if (!isdefined(level.coop_trigk))
        return 0;
    fired = 0;
    found = 0;
    sdone = 0;
    for (i = 0; i < level.coop_trigk.size; i++)
    {
        if (key != "" && level.coop_trigk[i] == key && isdefined(level.coop_trig[i]))
        {
            found++;
            if (isdefined(level.coop_trig[i].coop_done))
                sdone++;
            else
            {
                gated = 0;
                for (g = 0; g < level.coop_gate.size; g++)
                {
                    if (level.coop_gate[g] == key)
                        gated = 1;
                }
                if (gated)
                {
                    thread coop_trigger_gated(level.coop_trig[i], key);
                    coop_dbg("COOPTRG held " + key + " (never fired from the partner; only this player's own entry fires it)");
                }
                else if (distance(coop_peer_state(), level.player.origin) > 1500 && !coop_enemysync_trigger(level.coop_trig[i], key))
                {
                    // this PC's player is far from the partner (still at the spawn, say): the script of this world must not run ahead of him - the
                    // allies it spawns for the partner's area try to follow a player who is not on their friendly chain and the engine stops
                    // ("Sentient actor_ally_... is following the sentient player ... that is not on a friendly chain", guest crashes in trainyard).
                    // The key waits until this player is within 1500 units of the partner or fires the trigger himself.
                    thread coop_trigger_wait_near(level.coop_trig[i], key);
                    coop_dbg("COOPTRG waits " + key + " (this player is far from the partner)");
                }
                else
                {
                    level.coop_trig[i].coop_rt = gettime();
                    level.coop_trig[i] notify("trigger", level.player);
                    fired = 1;
                    if (getcvar("coop_trig_retry") == "on")
                        thread coop_trigger_refire(level.coop_trig[i], key);
                }
            }
        }
    }
    if (fired)
        coop_flag_applied(key);
    else if (found > 0)
        coop_dbg("COOPTRG recv " + key + " alreadyfired=" + sdone + " of " + found);
    else if (!isdefined(level.flag) || !isdefined(level.flag[key]))
        coop_dbg("COOPTRG recv " + key + " unknown here (no trigger, no flag)");
    return found;
}

coop_health_hud()
{
    // the partner's state is shown by the HUD menu next to the compass (tools/patch_menu.py patches ui/hud.menu): it reads these dvars,
    // so it hides and shows together with the compass
    setcvar("coop_partner_on", "0");
    setcvar("coop_partner_low", "0");
    setcvar("coop_partner", "");
    lastseq = -1;
    lastt = 0;
    shown = 0;
    lasthp = -1;
    for (;;)
    {
        wait 0.1;
        // the partner died: the survivor dies too, so the engine itself shows the original death screen and then reloads the checkpoint (both PCs hold
        // the host's checkpoint in every file it may load). The death is marked as induced: it is not reported back to the partner.
        if (coop_pop_peer_death())
        {
            wait 0.45;
            if (isdefined(level.coop_remote_fail) && gettime() - level.coop_remote_fail < 4000)
            {
                // the partner FAILED the mission: this player does not die, the screen greys out with the engine's own fail screen and the shared checkpoint is loaded
                level.coop_remote_fail = undefined;
                level.coop_induced = 1;
                coop_log("COOPFAIL the partner failed the mission: the engine's fail screen here (no death)");
                maps\_utility::missionFailedWrapper();
                coop_death_started();
                continue;
            }
            level.coop_induced = 1;
            for (kt = 0; kt < 6; kt++)
            {
                if (isdefined(level.player.health) && level.player.health > 0)
                    level.player doDamage(level.player.health + 1000, level.player.origin);
                wait 0.5;
                if (!isdefined(level.player.health) || level.player.health <= 0)
                    break;
            }
            if (!isdefined(level.player.health) || level.player.health <= 0)
                coop_death_started();
        }
        sq = coop_peer_seq();
        if (sq != lastseq)
        {
            lastseq = sq;
            lastt = gettime();
        }
        // hidden at once while the local player is dead (the compass goes with the death screen) and 2 s after the partner's packets stop
        ownhp = level.player.health;
        if (!isdefined(ownhp))
            ownhp = 1;
        if (ownhp <= 0 || gettime() - lastt > 2000)
        {
            if (shown)
            {
                setcvar("coop_partner_on", "0");
                setcvar("coop_partner", "");   // the value item has no on-test of its own: blank it so the figure never stays without its label
                lasthp = -1;
                shown = 0;
            }
            continue;
        }
        hp = coop_peer_health();
        if (hp != lasthp)
        {
            lasthp = hp;
            setcvar("coop_partner", hp + "%");
            if (hp <= 30)
                setcvar("coop_partner_low", "1");
            else
                setcvar("coop_partner_low", "0");
        }
        if (!shown)
        {
            setcvar("coop_partner_on", "1");
            shown = 1;
        }
    }
}

coop_level_watch()
{
    for (;;)
    {
        wait 0.5;
        s = coop_pending_level();
        if (s != "")
            changelevel(s, false);
    }
}

coop_key_alias(k)
{
    // downtown_sniper: the enemy sniper stands in one of five windows, chosen at random on EACH PC (script_noteworthy building1_floor1 on one PC,
    // building2_floor3 on the other); the five names mean the same character, so they share one key
    if (k == "building1_floor1" || k == "building1_floor2" || k == "building1_floor3" || k == "building2_floor1" || k == "building2_floor3")
        return "enemy_sniper";
    return k;
}

coop_vehicle_watch()
{
    // map-placed enemy machines that an objective counts (the tanks and the 88s of 88ridge / libya): both PCs have the same entities in the same order, so
    // "group name + index" names one of them on both PCs. When one dies here the partner's copy is blown up too (test switch coop_keykill "on").
    while (!isdefined(level.player))
        wait 0.1;
    level.coop_vkeys = [];
    wait 3;
    grp = [];
    grp[0] = "enemytank";
    grp[1] = "flak88s";
    // the other map-placed machines that a mission counts (script_noteworthy of script_vehicle entities, found by a scan of the maps): decoytown's two flak guns
    // (the radio / binocular artillery of the mission is enabled only after they are destroyed), the tanks of decoytrenches and toujane, the flak guns of
    // elalamein, toujane and rhine, the halftracks of moscow and trainyard
    grp[2] = "theflak";
    grp[3] = "flaknorth";
    grp[4] = "tank1";
    grp[5] = "tank2";
    grp[6] = "tank3";
    grp[7] = "tank4";
    grp[8] = "flak1";
    grp[9] = "flak2";
    grp[10] = "flak3";
    grp[11] = "walltank1";
    grp[12] = "walltank2";
    grp[13] = "flak88";
    grp[14] = "halftrack_obj2";
    grp[15] = "halftrack";
    cnt = 0;
    for (gi = 0; gi < grp.size; gi++)
    {
        ents = getentarray(grp[gi], "script_noteworthy");
        for (i = 0; i < ents.size; i++)
        {
            if (!isdefined(ents[i].classname) || ents[i].classname != "script_vehicle")
                continue;
            key = grp[gi] + "_" + i;
            level.coop_vkeys[key] = ents[i];
            ents[i] thread coop_vehicle_death(key);
            cnt++;
        }
    }
    if (cnt > 0)
        coop_log("COOPVEH tracking " + cnt + " map machines (tanks, flak guns, halftracks)");
}

coop_vehicle_death(key)
{
    self waittill("death");
    if (isdefined(self.coop_remote))
        return;
    if (getcvar("coop_keykill") != "on")
        return;
    if (!isdefined(self))
        return;
    coop_send_kill_key(self.origin, key);
    coop_log("COOPVEH destroyed here: " + key);
}

coop_npc_key(e)
{
    // the name a script gives a single character (script_noteworthy of its spawner, else the targetname); "" = none
    k = "";
    if (isdefined(e.script_noteworthy))
        k = e.script_noteworthy;
    else if (isdefined(e.targetname))
        k = e.targetname;
    if (k == "")
    {
        // Variant B (owner's decision, 2026-11-25): keyless actors get the class name as their key, so EVERY axis actor gets a
        // world id and no death falls back to "kill the nearest". The class name is used AS IS: the bridge validator
        // (SecWorldId) allows letters, digits, '_' and '-' up to 31 characters before '#', and a prefix such as "~" would be
        // rejected both by the character set and by the length (measured 2026-11-25: '~actor_axis_snow_wehr_reg_kar98k'
        // is 32 characters, so those deaths were dropped with "is not a world id").
        cn = "actor";
        if (isdefined(e.classname) && e.classname != "")
            cn = e.classname;
        k = cn;
    }
    return coop_key_alias(k);
}

coop_key_seen(k, e)
{
    // diagnostics of the kill-by-key test: every distinct key is written once to coop5.log
    if (k == "" || isdefined(level.coop_kseen[k]))
        return;
    level.coop_kseen[k] = 1;
    tn = "-";
    sn = "-";
    an = "-";
    if (isdefined(e.targetname))
        tn = e.targetname;
    if (isdefined(e.script_noteworthy))
        sn = e.script_noteworthy;
    if (isdefined(e.animname))
        an = e.animname;
    cn = "-";
    if (isdefined(e.classname))
        cn = e.classname;
    coop_dbg("COOPKEY seen key=" + k + " targetname=" + tn + " script_noteworthy=" + sn + " animname=" + an + " classname=" + cn);
}

coop_key_pending_hit(e, k)
{
    // a kill-by-key that arrived before this character was spawned here: it dies as soon as it appears (60 s at most)
    for (j = 0; j < level.coop_kpend.size; j++)
    {
        if (level.coop_kpend[j] == k && gettime() - level.coop_kpendt[j] < 60000)
        {
            level.coop_kpend[j] = "";
            e.coop_remote = true;
            e dodamage(e.health + 500, e.origin);
            coop_dbg("COOPKEY pending kill applied at its spawn: " + k);
            return;
        }
    }
}

coop_world_on()
{
    // Stage 1 of the world synchronisation, on by default: a death travels as the world id of the actor ("<key>#<n>") instead of a position,
    // so the partner kills that actor and not the nearest one. "coop_world off" (on both PCs) brings the old positional event back.
    if (getcvar("coop_world") == "off")
        return 0;
    return 1;
}

coop_world_hp_on()
{
    // health of axis actors: host-authoritative, on by default, independent switch so deaths can be tested alone ("coop_world_hp off")
    if (getcvar("coop_world_hp") == "off")
        return 0;
    return 1;
}

coop_wid(e)
{
    // The stable name of one actor: "<key>#<entity number>". The key is the script name (script_noteworthy/targetname,
    // alias-normalised) or, for a keyless actor, "~<classname>"; the number is the engine's entity number, assigned at
    // spawn. A name is handed out once and stored on the entity, it never changes while the actor lives.
    if (isdefined(e.coop_wid))
        return e.coop_wid;
    k = coop_npc_key(e);
    if (k == "")
        return "";
    // The suffix is the ENTITY NUMBER, not a per-key ordinal. The ordinal came out as the order the watcher happened to
    // sweep the actors (measured 2026-11-25: kar98k got #0..#5 for entity numbers 647,652,637,641,638,642), so two PCs
    // could hand the same soldier different numbers and a kill would hit the wrong man. The entity number is assigned by
    // the engine at spawn, so it does not depend on when a sweep runs. The bridge validator accepts "<key>#<digits>".
    n = 0;
    if (isdefined(e))
        n = int(e getentitynumber());
    w = k + "#" + n;
    e.coop_wid = w;
    level.coop_went[w] = e;
    // Determinism probe: with the entity number in the id, two runs of the same level (and, one day, two PCs) must name the
    // same actor with the same string. Compare the "COOPWID" lines of two runs.
    cn = "-";
    if (isdefined(e.classname))
        cn = e.classname;
    coop_dbg("COOPWID " + w + " ent=" + e getentitynumber() + " class=" + cn + " t=" + int(gettime()));
    if (!isdefined(level.coop_wlist))
        level.coop_wlist = [];
    level.coop_wlist[level.coop_wlist.size] = w;      // the flat list a snapshot walks (GSC has no getarraykeys)
    return w;
}

coop_world_pending(w)
{
    // a death that arrived before the actor was spawned here: reported once, the caller applies it at the spawn
    for (j = 0; j < level.coop_wpend.size; j++)
    {
        if (level.coop_wpend[j] == w && gettime() - level.coop_wpendt[j] < 60000)
        {
            level.coop_wpend[j] = "";
            return 1;
        }
    }
    return 0;
}

coop_world_apply(w)
{
    // The partner reported that THIS actor died. Kill exactly it here; if it is not spawned yet, wait for it (60 s at most).
    // There is no distance and no "nearest" in this path on purpose.
    if (!coop_world_on())
        return;
    e = undefined;
    if (isdefined(level.coop_went) && isdefined(level.coop_went[w]))
        e = level.coop_went[w];
    if (isdefined(e))
    {
        if (isalive(e))
        {
            e.coop_remote = true;
            e dodamage(e.health + 500, e.origin);
            coop_dbg("COOPW death applied: " + w);
        }
        else
            coop_dbg("COOPW death was already applied here: " + w);
        return;
    }
    if (level.coop_wpend.size >= 40)
    {
        coop_dbg("COOPW death dropped, the pending list is full: " + w);
        return;
    }
    level.coop_wpend[level.coop_wpend.size] = w;
    level.coop_wpendt[level.coop_wpendt.size] = gettime();
    coop_dbg("COOPW death waits, this actor has not spawned here yet: " + w);
}

coop_world_state_apply(w, hp)
{
    // Stage 1, health: the host's authoritative health of this actor. Applied only DOWNWARDS, so the damage the guest did itself is never
    // rolled back by an older packet; healing is ignored on purpose (an enemy a script heals is rare, a rubber-banding health bar is not).
    if (!coop_world_on() || !coop_world_hp_on() || !coop_is_guest())
        return;
    e = undefined;
    if (isdefined(level.coop_went) && isdefined(level.coop_went[w]))
        e = level.coop_went[w];
    if (!isdefined(e) || !isalive(e))
        return;
    cur = int(e.health);
    if (hp >= cur)
        return;
    if (hp <= 0)
    {
        e.coop_remote = true;
        e dodamage(e.health + 500, e.origin);
        coop_dbg("COOPW state killed: " + w);
        return;
    }
    e dodamage(cur - hp, e.origin);
    if (isdefined(e) && isalive(e))
        e.coop_hp_seen = int(e.health);
    coop_dbg("COOPW state applied: " + w + " -> " + hp);
}

coop_world_hit_apply(w, dmg)
{
    // Stage 1, health: damage the guest did to this actor, applied to the host's own copy, so the death the guest sees follows on the host too
    // (and two players shooting the same enemy kill it once, together).
    if (!coop_world_on() || !coop_world_hp_on() || coop_is_guest())
        return;
    if (dmg <= 0 || dmg > 1000)
        return;
    e = undefined;
    if (isdefined(level.coop_went) && isdefined(level.coop_went[w]))
        e = level.coop_went[w];
    if (!isdefined(e) || !isalive(e))
        return;
    e dodamage(dmg, e.origin);
    coop_dbg("COOPW damage claim applied: " + w + " " + dmg);
}

coop_world_pos_on()
{
    // Positions of axis actors: the body sync. ON by default - the owner plays without a console, so a switch that has to be
    // typed in by hand is a switch that never gets typed. "set coop_world_pos off" still disables it for an A/B test.
    if (getcvar("coop_world_pos") == "off")
        return 0;
    return 1;
}

coop_world_auto_fix()
{
    // The owner plays without a console: a switch that has to be typed in by hand is a switch that never gets typed, and a stale
    // "seta coop_world_pos off" left by an earlier test round would silently kill the whole body sync. So unless an explicit manual
    // marker is present, the enemy-sync switches are set to the intended defaults at level start.
    //   set coop_world_manual on   -> keep whatever the config says (that is the A/B mode for a two-PC comparison)
    if (getcvar("coop_world_manual") == "on")
    {
        coop_dbg("COOPW manual mode: the switches are taken from the config as they are");
        return;
    }
    if (getcvar("coop_world_pos") != "on")
    {
        coop_dbg("COOPW coop_world_pos was [" + getcvar("coop_world_pos") + "] - set to on (the default)");
        setcvar("coop_world_pos", "on");
    }
    if (getcvar("coop_world_hybrid") != "on")
    {
        coop_dbg("COOPW coop_world_hybrid was [" + getcvar("coop_world_hybrid") + "] - set to on (the default)");
        setcvar("coop_world_hybrid", "on");
    }
    coop_dbg("COOPW switches: pos=" + getcvar("coop_world_pos") + " hybrid=" + getcvar("coop_world_hybrid") + " freeze=" + getcvar("coop_world_freeze") + " fire=" + getcvar("coop_world_fire") + " anim=" + getcvar("coop_world_anim"));
}

coop_world_hybrid_on()
{
    // Hybrid body sync (the default): the guest's AI keeps thinking, but its goal is the host's position (setgoalpos), so the
    // body walks to the same place and the animations/decisions stay local. "coop_world_hybrid off" brings back the frozen
    // mode (host-authoritative bodies, coop_world_freeze).
    if (getcvar("coop_world_hybrid") == "off")
        return 0;
    return 1;
}

coop_world_fire_on()
{
    // Enemy fire, host side: the guest's copies of the enemies are frozen and never shoot, so the host decides which of its
    // enemies has the guest's player in sight and reports the damage (PH). OPT-IN: "coop_world_fire on" on the host.
    // Hybrid mode: the guest's enemies think and shoot on their own, so this channel would double the damage: off.
    if (coop_world_hybrid_on())
        return 0;
    if (getcvar("coop_world_fire") != "on")
        return 0;
    return 1;
}
coop_world_anim_on()
{
    // Animation channel, independent of the position channel: the host sends the actor's animation words, the guest writes them
    // into its frozen copy. OPT-IN ("coop_world_anim on" on both PCs).
    if (getcvar("coop_world_anim") != "on")
        return 0;
    return 1;
}

coop_world_bind_near(w, org)
{
    // The host's numbering does not have to match ours: on levels with wave spawners the entity numbers differ between two
    // PCs (measured 2026-11-25, docs/ID_DETERMINISM.md), so a world id the guest has never seen cannot be looked up. Bind it
    // once to our own actor of the same kind nearest to the position the host reported, and use that from then on.
    // getsubstr takes (string, start, END): the third argument is an index, not a length (the stock scripts use it that way)
    cut = -1;
    for (i = 0; i < 44; i++)
    {
        c = getsubstr(w, i, i + 1);
        if (c == "" || c == "#")
            break;
        cut = i;
    }
    if (cut < 0 || !isdefined(org))
        return undefined;
    key = getsubstr(w, 0, cut + 1);   /* end index is exclusive: cut points at the last key character */
    if (key == "")
        return undefined;
    best = undefined;
    bd = 400;                 /* the search radius: the host position and our nearest actor of the same kind can be a few hundred units apart when the numbering differs */
    ais = getaiarray("axis");
    for (i = 0; i < ais.size; i++)
    {
        e = ais[i];
        if (!isdefined(e) || !isalive(e) || !isdefined(e.origin))
            continue;
        if (isdefined(e.coop_hostwid))
            continue;                 // already carries a partner id (our own id is beside the point: the numbering may differ)
        if (coop_npc_key(e) != key)
            continue;
        d = distance(e.origin, org);
        if (d < bd)
        {
            bd = d;
            best = e;
        }
    }
    return best;
}
coop_player_hit_apply(w, dmg)
{
    // The host reports that one of its enemies hit us. Our own copy of that enemy is frozen (think off) and never fires by itself,
    // so applying the damage here is what makes the guest's fight real. The direction comes from the actor when we know it.
    if (dmg <= 0 || !isdefined(level.player) || !isdefined(level.player.health))
        return;
    if (level.player.health <= 0)
        return;
    org = level.player.origin;
    if (isdefined(level.coop_went) && isdefined(level.coop_went[w]) && isdefined(level.coop_went[w].origin))
        org = level.coop_went[w].origin;
    level.player dodamage(dmg, org);
    coop_dbg("COOPHIT applied: " + w + " dmg=" + dmg + " health=" + level.player.health);
}
coop_friendly_fire_watch()
{
    // Friendly fire is a shared failure: an ally hit by the local player fails the mission on BOTH PCs. The stock
    // maps\_utility::missionFailedWrapper() is already patched to tell the partner (coop_mission_failed -> "coop_missionfailed"),
    // and the partner then reloads the same shared checkpoint. "coop_friendlyfire off" disables the rule.
    if (getcvar("coop_friendlyfire") == "off")
        return;
    while (!isdefined(level.player))
        wait 0.1;
    for (;;)
    {
        wait 0.5;
        allies = getaiarray("allies");
        for (i = 0; i < allies.size; i++)
        {
            e = allies[i];
            if (!isdefined(e) || isdefined(e.coop_ff_watched))
                continue;
            e.coop_ff_watched = 1;
            e thread coop_friendly_fire_one();
        }
    }
}

coop_friendly_fire_one()
{
    // wait for the first damage that came from the local player; the engine gives the attacker with the notification
    for (;;)
    {
        self waittill("damage", amount, attacker);
        if (isdefined(self.coop_ff_done))
            return;
        if (!isdefined(attacker) || attacker != level.player)
            continue;
        if (isdefined(level.missionfailed) && level.missionfailed)
            return;
        if (isdefined(level.coop_ff_lock))
            return;                       /* one failure per life: two allies hit in the same frame are one event */
        level.coop_ff_lock = 1;
        self.coop_ff_done = 1;
        coop_log("COOPFF an ally was hit by the local player: the mission fails on both PCs (shared checkpoint)");
        maps\_utility::missionFailedWrapper();
        return;
    }
}

coop_world_pos_apply(w, org, yaw)
{
    // The host says where this actor stands. Correct the local copy only when it has drifted far enough to be noticed, and use the engine's own
    // smoothing when it is close: the sentient method `lerpposition(origin, angles)` (animscripts/predict.gsc) eases the body there over the next
    // frames instead of snapping. Far away a teleport is the only reliable way. `.origin`/`.angles` on an AI are refused by the engine
    // ("cannot directly set the origin on AI.  Use the teleport command instead"), so these two calls are the whole toolbox.
    if (!coop_world_on() || !coop_world_pos_on() || !coop_is_guest())
        return;
    e = undefined;
    if (isdefined(level.coop_went) && isdefined(level.coop_went[w]))
        e = level.coop_went[w];
    if (!isdefined(e) && coop_world_pos_on() && coop_is_guest())
    {
        // Negative cache: an id that has no local actor is retried at most every 2 s. Without it every packet of that actor
        // re-ran the whole nearest-actor search (2817 attempts for 57 ids in the first two-PC run) and flooded the log.
        nowb = gettime();
        if (!isdefined(level.coop_wbfail))
            level.coop_wbfail = [];
        retry = 1;
        if (isdefined(level.coop_wbfail[w]) && nowb - int(level.coop_wbfail[w]) < 2000)
            retry = 0;
        if (!retry)
            return;
        coop_dbg("COOPW unknown id, trying to bind: " + w);
        // unknown id: bind it to our own actor of the same kind nearest to the host's position (see coop_world_bind_near)
        e = coop_world_bind_near(w, org);
        if (isdefined(e))
        {
            level.coop_went[w] = e;
            e.coop_hostwid = w;          // this actor answers to the partner's id from now on
            coop_bind_wid(w, e getentitynumber());
            coop_dbg("COOPW bound by position: " + w + " -> ent " + (e getentitynumber()));
        }
        else
            level.coop_wbfail[w] = nowb;
    }
    if (!isdefined(e) || !isalive(e) || !isdefined(e.origin))
        return;
    d = distance(e.origin, org);
    dy = 0;
    if (isdefined(e.angles))
    {
        dy = int(e.angles[1]) - yaw;
        while (dy > 180)
            dy = dy - 360;
        while (dy < -180)
            dy = dy + 360;
    }
    if (d < 24 && dy < 15 && dy > -15)
        return;
    if (coop_world_hybrid_on() && isai(e))
    {
        // Hybrid: do not move the body directly. The local AI is told where to walk (setgoalpos) and at most every 400 ms, so it
        // paths and animates on its own; the target stays the local player, so it fights instead of standing. A hard teleport is
        // kept only for the case where the goal cannot close the gap (stuck in geometry/vehicle).
        now = gettime();
        if (d > 400)
        {
            e teleport(org, (0, yaw, 0));
            coop_dbg("COOPW hybrid teleport: " + w + " d=" + int(d));
            return;
        }
        // Stuck detection: a body that has not come closer for 1.5 s (blocked by geometry, or the pathing gave up) is put in
        // place directly instead of being asked again and again. This is what kept the copies drifting apart in the first
        // two-PC run.
        // A body is only "stuck" when it has not MOVED AT ALL for 2 s while the goal is still far: measuring the distance to the
        // goal gave false positives (72 teleports in 2.6 minutes) because a body that walks around an obstacle moves but does not get
        // closer for a moment. Now the body's own movement is what matters.
        if (!isdefined(e.coop_borig) || distance(e.coop_borig, e.origin) > 10)
        {
            e.coop_borig = e.origin;
            e.coop_bt = now;
        }
        else if (d > 150 && now - int(e.coop_bt) > 2000)
        {
            e teleport(org, (0, yaw, 0));
            e.coop_borig = org;
            e.coop_bt = now;
            coop_dbg("COOPW hybrid unstuck teleport: " + w + " d=" + int(d));
            return;
        }
        if (!isdefined(e.coop_gt) || now - int(e.coop_gt) >= 200)
        {
            e setgoalpos(org);
            if (!isdefined(e.coop_tgt))
            {
                // setgoalpos only: the engine accepts settargetentity for turrets ("entity type ... is not a turret" otherwise)
                // and that runtime error stops the whole receive thread, so every later position/death/damage packet is lost.
                // The actor already picks the local player as its target on its own; the hybrid mode only steers walking.
                e.goalradius = 48;
                e.coop_tgt = 1;
            }
            e.coop_gt = now;
            coop_dbg("COOPW hybrid goal: " + w + " d=" + int(d) + " dy=" + dy);
        }
        return;
    }
    if (d > 300)
        e teleport(org, (0, yaw, 0));
    else
    {
        // the engine refuses lerpposition unless the actor's anim mode is 'nophysics' ("cannot lerp position if animMode is
        // not 'nophysics'", measured 2026-11-25 - it stopped the receive thread and paused the game). animscripts/predict.gsc
        // does exactly this: nophysics, lerp, then 'none'.
        e animMode("nophysics");
        e lerpposition(org, (0, yaw, 0));
        e animMode("none");
    }
    coop_dbg("COOPW position applied: " + w + " d=" + int(d) + " dy=" + dy);
}

coop_world_snapshot()
{
    // Resync: the host replays the state of every actor it knows. Dead ones go out as WD (the guest kills its copy, or queues it if the actor
    // has not spawned there yet), living ones as WH (the guest takes the health down to ours). No new format: the same two events, in a burst.
    if (coop_is_guest() || (coop_peer_solo() && getcvar("coop_solo_loop") != "on") || !coop_world_on())
        return;
    if (!isdefined(level.coop_wlist))
        return;
    n = 0;
    for (i = 0; i < level.coop_wlist.size; i++)
    {
        w = level.coop_wlist[i];
        if (w == "" || !isdefined(level.coop_went[w]))
            continue;
        e = level.coop_went[w];
        if (isalive(e))
        {
            if (coop_world_hp_on() && isdefined(e.health))
                coop_send_world_state(w, int(e.health));
        }
        else
            coop_send_world(w);
        n = n + 1;
        if (n % 10 == 0)
            wait 0.05;                                  // a hundred packets at once would flood the link for a moment
    }
    coop_dbg("COOPW snapshot sent: " + n + " actors");
}

coop_world_request()
{
    // the guest: ask the host for a snapshot. Its own world is fresh after a start, after F7 and after a reconnect, so everything it knew
    // about deaths and health is gone; the host replies with WD/WH for every actor it knows.
    if (!coop_is_guest() || coop_peer_solo())
        return;
    coop_world_ask();
}

coop_compass_partner()
{
    while (!isdefined(level.player))
        wait 0.2;
    wait 0.5;
    added = 0;
    vis = 0;
    for (;;)
    {
        wait 0.15;
        if (coop_link_active() && isdefined(level.coop_puppet_origin))
        {
            if (!added)
            {
                objective_add(15, "current", "", level.coop_puppet_origin);
                objective_icon(15, "objective_friendly");
                added = 1;
                vis = 1;
            }
            else
            {
                if (!vis)
                {
                    objective_state(15, "current");
                    vis = 1;
                }
                objective_position(15, level.coop_puppet_origin);
            }
        }
        else if (added && vis)
        {
            objective_state(15, "invisible");
            vis = 0;
        }
    }
}

coop_manual_save()
{
    // F5: save the game now. The campaign has no manual save, but the stock scripts save themselves through savegamenocommit +
    // commitsave, so the same pair is used here. The bridge sees the key and injects "set coop_save 1"; this thread polls it,
    // resets it and saves. The file is named "<map>-<n>" so the existing checkpoint sharing picks it up and sends it to the
    // partner, exactly like an autosave; numbering starts at 50 to stay clear of the game's own autosave numbers.
    while (!isdefined(level.player))
        wait 0.2;
    if (!isdefined(level.coop_saven))
        level.coop_saven = 50;
    for (;;)
    {
        wait 0.15;
        if (getcvar("coop_save") != "1")
            continue;
        // Only the host saves: the guest cannot create checkpoints in co-op, its save would sit next to the one it receives.
        if (coop_is_guest())
        {
            setcvar("coop_save", "0");
            coop_dbg("COOPSAVE: ignored - this PC is the guest, only the host saves");
            continue;
        }
        setcvar("coop_save", "0");
        if (isdefined(level.missionfailed) && level.missionfailed)
        {
            coop_dbg("COOPSAVE: the mission has failed, not saving");
            continue;
        }
        if (isdefined(level.isSaving) && level.isSaving)
        {
            coop_dbg("COOPSAVE: a save is already running");
            continue;
        }
        m = getcvar("mapname");
        if (m == "")
        {
            coop_dbg("COOPSAVE: no map name, not saving");
            continue;
        }
        n = int(level.coop_saven);
        level.coop_saven = n + 1;
        // The ENGINE prefixes the map itself: passing "demolition-52" produced "demolition-demolition-52", which the partner
        // cannot match to a map. So only the number is passed; the resulting file is "<map>-<n>" exactly like an autosave.
        nm = "" + n;
        im = "levelshots/autosave/autosave_" + m + n;
        coop_dbg("COOPSAVE: saving " + m + "-" + n);
        level.isSaving = true;
        id = savegamenocommit(nm, &"AUTOSAVE_AUTOSAVE", im);
        if (id < 0)
        {
            level.isSaving = false;
            coop_dbg("COOPSAVE: FAILED (savegamenocommit returned " + id + ")");
            continue;
        }
        wait 1.5;
        commitsave(id);
        level.isSaving = false;
        coop_dbg("COOPSAVE: saved " + m + "-" + n + " (id " + id + ")");
    }
}
coop_world_prune()
{
    // The two PCs run their own spawners, so one of them ends up with enemies the other never had. Those extras are never killed
    // by a death packet (the host does not know their ids), so the guest keeps fighting men that do not exist on the host and the
    // counts drift apart. Here the guest periodically asks for a snapshot and prunes its own tracked actors that never got a
    // host id: the host does not have them, so they are removed. Conservative on purpose - only actors that were NEVER bound,
    // alive, near enough for the host to have reported them, and missing from two snapshots in a row.
    if (getcvar("coop_world_prune") == "off")
        return;
    while (!isdefined(level.player))
        wait 0.2;
    for (;;)
    {
        wait 30;
        if (!coop_is_guest() || !coop_world_on() || coop_peer_solo())
            continue;
        coop_world_ask();
        wait 3;
        if (!isdefined(level.coop_went))
            continue;
        killed = 0;
        if (isdefined(level.coop_wlist))
        {
            for (i = 0; i < level.coop_wlist.size; i++)
            {
                w = level.coop_wlist[i];
                if (w == "" || !isdefined(level.coop_went[w]))
                    continue;
                e = level.coop_went[w];
                if (!isdefined(e) || !isalive(e) || !isdefined(e.origin))
                    continue;
                if (isdefined(e.coop_hostwid))
                    continue;                                  // the host knows this one: never touch it
                if (distance(e.origin, level.player.origin) > 2500)
                    continue;                                  // the host only reports what is near it
                if (!isdefined(e.coop_miss))
                    e.coop_miss = 0;
                e.coop_miss = int(e.coop_miss) + 1;
                if (int(e.coop_miss) >= 2)
                {
                    coop_dbg("COOPW pruned (the host never had it): " + w);
                    e dodamage(9999, e.origin);
                    killed = killed + 1;
                }
            }
        }
        if (killed > 0)
            coop_dbg("COOPW pruned " + killed + " actor(s) the host does not have");
    }
}
coop_world_request_later()
{
    // the host may still be loading when the guest starts, so the request is repeated a few times; every answer is idempotent
    wait 4;
    coop_world_request();
    wait 8;
    coop_world_request();
    wait 12;
    coop_world_request();
    wait 20;
    coop_world_request();
    wait 30;
    coop_world_request();
}

coop_probe_scan()
{
    // Engine work, dev only: "coop_probe 1" -> every 8 s hand the bridge the entity number of one actor; the bridge samples that actor's
    // memory read-only for ~6 s and appends the field map to coop_probe.txt next to the game exe. It changes nothing in the game.
    if (getcvar("coop_probe") != "1")
        return;
    while (!isdefined(level.player))
        wait 0.1;
    alive_done = 0;
    dead_done = 0;
    coop_log("COOPP scan: enabled (axis " + getaiarray("axis").size + ", allies " + getaiarray("allies").size + ")");
    for (;;)
    {
        wait 6;
        if (alive_done < 4)
        {
            ai = getaiarray("axis");
            best = undefined;
            bd = 100000;
            for (i = 0; i < ai.size; i++)
            {
                if (!isalive(ai[i]) || !isdefined(ai[i].origin))
                    continue;
                d = distance(ai[i].origin, level.player.origin);
                if (d < bd)
                {
                    bd = d;
                    best = ai[i];
                }
            }
            tag = "axis";
            if (!isdefined(best))
            {
                // no enemy alive anywhere: a friendly actor is the same kind of sentient (same entity structure, same AI fields)
                ai = getaiarray("allies");
                bd = 100000;
                for (i = 0; i < ai.size; i++)
                {
                    if (!isalive(ai[i]) || !isdefined(ai[i].origin))
                        continue;
                    d = distance(ai[i].origin, level.player.origin);
                    if (d < bd)
                    {
                        bd = d;
                        best = ai[i];
                    }
                }
                tag = "ally";
            }
            if (isdefined(best))
            {
                en = best getentitynumber();
                coop_log("COOPP probe: living " + tag + ", entity " + en + ", distance " + int(bd));
                ok = coop_probe_actor(en, tag);
                if (ok == 1)
                    alive_done = alive_done + 1;
            }
            else
                coop_log("COOPP probe: no living actor to probe yet");
        }
        if (dead_done < 2 && isdefined(level.coop_wlist))
        {
            for (i = 0; i < level.coop_wlist.size; i++)
            {
                w = level.coop_wlist[i];
                if (!isdefined(level.coop_went[w]))
                    continue;
                e = level.coop_went[w];
                if (isdefined(e) && !isalive(e))
                {
                    en = e getentitynumber();
                    coop_log("COOPP probe: dead actor " + w);
                    ok = coop_probe_actor(en, "dead");
                    if (ok == 1)
                        dead_done = dead_done + 1;
                    break;
                }
            }
        }
        if (alive_done >= 4 && dead_done >= 2)
            return;
    }
}

coop_probe_slots()
{
    // Engine work, dev only: "coop_probe_slots 1" -> walk the actor pool (32 slots, stride 0x21A4) and let the bridge sample the AI state
    // of one occupied slot at a time. The bridge checks the in-use byte (+0x2110) itself and answers 0 for a free slot.
    if (getcvar("coop_probe_slots") != "1")
        return;
    while (!isdefined(level.player))
        wait 0.1;
    done = 0;
    for (;;)
    {
        for (i = 0; i < 32; i++)
        {
            ok = coop_probe_slot(i, "ai");
            if (ok == 1)
            {
                coop_log("COOPP slot probe: actor slot " + i);
                wait 22;
                done = done + 1;
                if (done >= 4)
                    return;
            }
        }
        wait 15;
    }
}

coop_split_pair(s, which)
{
    // The bridge packs "<world id> <number>" into one string (the script-function table holds 64 entries, so pairs of
    // pop/dmg built-ins were merged). which 0 returns the id, 1 the number.
    out = "";
    seen = 0;
    for (i = 0; i < 64; i++)
    {
        c = getsubstr(s, i, i + 1);
        if (c == "")
            break;
        if (c == " ")
        {
            seen = 1;
            continue;
        }
        if (which == 0 && seen == 0)
            out = out + c;
        else if (which == 1 && seen == 1)
            out = out + c;
    }
    return out;
}
coop_world_recv(){
    while (!isdefined(level.player))
        wait 0.1;
    if (!isdefined(level.coop_wpend))
    {
        level.coop_wpend = [];
        level.coop_wpendt = [];
    }
    if (coop_is_guest())
    {
        coop_world_request();                    // our world is fresh: everything we knew about deaths and health is gone
        thread coop_world_request_later();
    }
    for (;;)
    {
        wait 0.1;
        if (!isdefined(level.coop_recvn))
            level.coop_recvn = 0;
        level.coop_recvn = level.coop_recvn + 1;
        if (level.coop_recvn == 1)
            iprintln("COOPW recv loop entered");
        if (!coop_is_guest() && coop_world_resync())
            coop_world_snapshot();
        w = coop_world_pop();
        while (w != "")
        {
            coop_world_apply(w);
            // the host is the authority: every kill claim it receives is answered with the authoritative death, so a lost packet cannot
            // leave the guest with a live copy of an actor that is dead on the host
            if (!coop_is_guest() && !coop_peer_solo())
                coop_send_world(w);
            w = coop_world_pop();
        }
        sw = coop_world_state_pop();
        while (sw != "")
        {
            coop_world_state_apply(sw, coop_world_state_hp());
            sw = coop_world_state_pop();
        }
        hw = coop_world_hit_pop();
        while (hw != "")
        {
            coop_world_hit_apply(coop_split_pair(hw, 0), int(coop_split_pair(hw, 1)));
            hw = coop_world_hit_pop();
        }
        pw = coop_world_pos_pop();
        while (pw != "")
        {
            coop_world_pos_apply(pw, coop_world_pos_org(), coop_world_pos_yaw());
            pw = coop_world_pos_pop();
        }
        ph = coop_player_hit_pop();
        while (ph != "")
        {
            if (coop_world_on() && coop_is_guest())
                coop_player_hit_apply(coop_split_pair(ph, 0), int(coop_split_pair(ph, 1)));
            ph = coop_player_hit_pop();
        }
        if (level.coop_wpend.size > 8)
        {
            np = [];
            nt = [];
            for (j = 0; j < level.coop_wpend.size; j++)
            {
                if (level.coop_wpend[j] == "")
                    continue;
                if (gettime() - level.coop_wpendt[j] >= 60000)
                    continue;
                np[np.size] = level.coop_wpend[j];
                nt[nt.size] = level.coop_wpendt[j];
            }
            level.coop_wpend = np;
            level.coop_wpendt = nt;
        }
    }
}

coop_dev_view()
{
    // dev: "set coop_dev_view <world id>" moves the player in front of that actor, so a screenshot shows how the frozen
    // body looks. One shot: the cvar is cleared after the jump.
    for (;;)
    {
        wait 0.5;
        if (!isdefined(level.player))
            continue;
        // dev: "set coop_dev_bring <world id>" teleports that (frozen) actor two metres in front of the player, so a screenshot
        // shows it in the open instead of wherever it happens to stand
        bw = getcvar("coop_dev_bring");
        if (bw != "" && isdefined(level.coop_went) && isdefined(level.coop_went[bw]))
        {
            be = level.coop_went[bw];
            if (isdefined(be) && isalive(be))
            {
                pang = level.player getplayerangles();
                bfw = anglestoforward((0, pang[1], 0));
                bpos = level.player.origin + (bfw[0] * 200, bfw[1] * 200, 0);
                be teleport(bpos, (0, pang[1] + 180, 0));
                setcvar("coop_dev_bring", "");
                coop_dbg("COOPDEV: moved " + bw + " in front of the player");
            }
        }
        w = getcvar("coop_dev_view");
        if (w == "" || !isdefined(level.coop_went) || !isdefined(level.coop_went[w]))
            continue;
        e = level.coop_went[w];
        if (!isdefined(e) || !isalive(e) || !isdefined(e.origin))
            continue;
        ang = 0;
        if (isdefined(e.angles))
            ang = e.angles[1];
        // normalize: the engine expects a sane yaw, and ang + 180 could exceed 360
        while (ang > 360)
            ang = ang - 360;
        while (ang < -360)
            ang = ang + 360;
        look = ang + 180;
        while (look > 180)
            look = look - 360;
        while (look < -180)
            look = look + 360;
        efw = anglestoforward((0, ang, 0));
        p = e.origin + (efw[0] * 170, efw[1] * 170, 55);   /* in front of the actor, at eye height: vector*float is not allowed in GSC, and its own spot puts the camera in the floor */
        level.player setorigin(p);
        level.player setplayerangles((0, look, 0));
        setcvar("coop_dev_view", "");
        coop_dbg("COOPDEV: player moved in front of " + w);
    }
}
coop_world_dump()
{
    // stage 0 of the world synchronisation: every 5 s one row per actor into coop_world.csv (coop_world_dump "off" silences it).
    // It changes nothing in the world: it only records what each PC sees, so tools/compare_world.py can measure the divergence.
    if (getcvar("coop_world_dump") == "off")
        return;
    while (!isdefined(level.player))
        wait 0.1;
    for (;;)
    {
        wait 5;
        if (!isdefined(level.player))
            continue;
        mn = getcvar("mapname");
        pl = level.player;
        hp = 0;
        if (isdefined(pl.health))
            hp = int(pl.health);
        coop_wlog(mn + ",player,-,0,1," + hp + "," + int(pl.origin[0]) + "," + int(pl.origin[1]) + "," + int(pl.origin[2]) + ",-,-1");
        coop_world_dump_side(mn, "axis");
        coop_world_dump_side(mn, "allies");
    }
}

coop_world_dump_side(mn, side)
{
    ai = getaiarray(side);
    for (i = 0; i < ai.size; i++)
    {
        e = ai[i];
        if (!isdefined(e))
            continue;
        k = coop_npc_key(e);
        if (k == "")
            k = "-";
        al = 0;
        if (isalive(e))
            al = 1;
        hp = 0;
        if (isdefined(e.health))
            hp = int(e.health);
        o = (0, 0, 0);
        if (isdefined(e.origin))
            o = e.origin;
        w = "-";
        if (isdefined(e.coop_wid))
            w = e.coop_wid;
        en = -1;
        if (isdefined(e))
            en = e getentitynumber();
        coop_wlog(mn + "," + side + "," + k + "," + i + "," + al + "," + hp + "," + int(o[0]) + "," + int(o[1]) + "," + int(o[2]) + "," + w + "," + en);
    }
}
coop_enemy_watch()
{
    while (!isdefined(level.player))
        wait 0.1;
    ents = [];
    poss = [];
    keys = [];
    wids = [];
    level.coop_wn = [];
    level.coop_went = [];
    if (!isdefined(level.coop_wpend))
    {
        level.coop_wpend = [];
        level.coop_wpendt = [];
    }
    level.coop_keymax = [];
    level.coop_kseen = [];
    if (!isdefined(level.coop_kpend))
    {
        level.coop_kpend = [];
        level.coop_kpendt = [];
    }
    for (;;)
    {
        wait 0.25;
        // test switch: kill events of single named characters carry their key (coop_keykill "on" on BOTH PCs)
        kon = 0;
        if (getcvar("coop_keykill") == "on")
            kon = 1;
        ne = [];
        np = [];
        nk = [];
        nw = [];
        won = coop_world_on();
        for (i = 0; i < ents.size; i++)
        {
            e = ents[i];
            if (isdefined(e) && isalive(e))
            {
                ne[ne.size] = e;
                np[np.size] = e.origin;
                nk[nk.size] = keys[i];
                nw[nw.size] = wids[i];
            }
            else if (isdefined(e))
            {
                if (!isdefined(e.coop_remote))
                {
                    k = keys[i];
                    w = wids[i];
                    if (won && w != "")
                        coop_send_world(w);                 // the death names the actor: no distance, no "nearest"
                    // only a key that never had two living characters at once is a single character (a crowd shares its key)
                    else if (kon && k != "" && isdefined(level.coop_keymax[k]) && level.coop_keymax[k] == 1)
                        coop_send_kill_key(poss[i], k);
                    else
                    {
                        coop_dbg("COOPW death without a world id (the actor has no script name), sent by position: " + poss[i][0] + " " + poss[i][1] + " " + poss[i][2]);
                        coop_send_kill(poss[i]);
                    }
                }
            }
        }
        ents = ne;
        poss = np;
        keys = nk;
        wids = nw;
        ai = getaiarray("axis");
        cnt = [];
        for (i = 0; i < ai.size; i++)
        {
            k = coop_npc_key(ai[i]);
            if (k != "")
            {
                if (!isdefined(cnt[k]))
                    cnt[k] = 0;
                cnt[k] = cnt[k] + 1;
            }
        }
        for (i = 0; i < ai.size; i++)
        {
            k = coop_npc_key(ai[i]);
            if (k != "" && (!isdefined(level.coop_keymax[k]) || cnt[k] > level.coop_keymax[k]))
                level.coop_keymax[k] = cnt[k];
            if (!isdefined(ai[i].coop_tracked))
            {
                ai[i].coop_tracked = true;
                w = "";
                if (won)
                    w = coop_wid(ai[i]);
                ents[ents.size] = ai[i];
                poss[poss.size] = ai[i].origin;
                keys[keys.size] = k;
                wids[wids.size] = w;
                // Animation channel (Stage 5): the bridge needs to know which entity this world id is on this PC. The host reads
                // the actor's animation words from its pool slot and sends them; the guest writes them into its own copy.
                if (w != "")
                    coop_bind_wid(w, ai[i] getentitynumber());
                // Stage 5, opt-in ("coop_world_freeze on" on the guest): this actor's body is driven by the host, so switch its
                // own think off. The gate is data only: the bridge keeps entity+0x138 out of reach, and FUN_004DA090 then never
                // calls the actor's think. Without it a received position is undone by the local AI within seconds.
                if (won && w != "" && coop_is_guest() && coop_world_pos_on() && getcvar("coop_world_freeze") == "on" && !coop_world_hybrid_on())
                {
                    coop_freeze(ai[i] getentitynumber());
                    ai[i].coop_frozen = 1;
                    coop_dbg("COOPW stage5: think off for " + w);
                }
                if (won && w != "" && coop_world_pending(w))
                {
                    // the partner killed this actor before it spawned here: it dies the moment it appears
                    ai[i].coop_remote = true;
                    ai[i] dodamage(ai[i].health + 500, ai[i].origin);
                    coop_dbg("COOPW pending death applied at the spawn: " + w);
                }
                if (kon)
                {
                    coop_key_seen(k, ai[i]);
                    if (k != "")
                        coop_key_pending_hit(ai[i], k);
                }
            }
        }
        // Late freeze: coop_world_freeze can be switched on after actors are already tracked (the switch is a cvar, so a
        // player can enable it mid-mission), and every tracked actor that has no freeze mark yet gets one here.
        // dev: "set coop_dev_kill_idx <n>" deals lethal damage to the n-th tracked actor (no "#" in a console value: the engine cuts it)
        ki = getcvar("coop_dev_kill_idx");
        if (ki != "")
        {
            kn = int(ki);
            if (kn >= 0 && kn < ents.size && isdefined(ents[kn]) && isalive(ents[kn]))
            {
                ents[kn] dodamage(9999, ents[kn].origin);
                coop_dbg("COOPDEV: 9999 damage to index " + kn + " (" + wids[kn] + ")");
            }
            setcvar("coop_dev_kill_idx", "");
        }
        // A frozen actor cannot die on its own: its think is what runs the death transition, and we keep that switched off. So as soon as
        // its health reaches zero, hand the actor back to its own AI and let the engine finish the death.
        for (i = 0; i < ents.size; i++)
        {
            e = ents[i];
            if (!isdefined(e) || !isalive(e) || !isdefined(e.coop_frozen) || e.coop_frozen != 1)
                continue;
            if (!isdefined(e.health) || e.health > 0)
                continue;
            coop_freeze(e getentitynumber(), 0);
            // the walk animation keeps running while think is off; clearing it lets the engine switch the body to its death pose
            if (isalive(e))
                e clearanim();
            e.coop_frozen = 0;
            coop_dbg("COOPW think released for death: " + wids[i]);
        }
        if (won && coop_is_guest() && coop_world_pos_on() && getcvar("coop_world_freeze") == "on" && !coop_world_hybrid_on())
        {
            for (i = 0; i < ents.size; i++)
            {
                e = ents[i];
                if (!isdefined(e) || !isalive(e) || isdefined(e.coop_frozen))
                    continue;
                if (wids[i] == "")
                    continue;
                coop_freeze(e getentitynumber());
                e.coop_frozen = 1;
                coop_dbg("COOPW stage5: think off (late) for " + wids[i]);
            }
        }
        // Stage 1, health: only a decrease matters (the other PC never raises health back). The host sends the new value, the guest sends a
        // damage claim; coop_hp_seen makes sure a change applied from a packet is never reported back as our own damage.
        if (won && coop_world_hp_on())
        {
            for (i = 0; i < ents.size; i++)
            {
                e = ents[i];
                w = wids[i];
                if (w == "" || !isdefined(e) || !isalive(e) || !isdefined(e.health))
                    continue;
                hp = int(e.health);
                if (!isdefined(e.coop_hp_seen))
                {
                    e.coop_hp_seen = hp;
                    if (!coop_is_guest())
                        coop_send_world_state(w, hp);      // the guest learns the health of an actor it has only just seen
                    continue;
                }
                prev = int(e.coop_hp_seen);
                if (hp == prev)
                    continue;
                e.coop_hp_seen = hp;
                if (hp > prev || isdefined(e.coop_remote))
                    continue;
                if (coop_is_guest())
                    coop_send_world_hit(w, prev - hp);
                else
                    coop_send_world_state(w, hp);
            }
        }
        // Stage 2 (coarse): the host says where its actors stand. Only when one has moved or turned enough, at most 40 per tick, only near
        // the local player; the guest teleports its copy to that point (coop_world_pos_apply).
        if (won && coop_world_pos_on() && !coop_is_guest())
        {
            sent = 0;
            has_peer = (coop_peer_seq() > 0);
            peer_org = (0, 0, 0);
            if (has_peer)
                peer_org = coop_peer_state();
            for (i = 0; i < ents.size && sent < 40; i++)
            {
                e = ents[i];
                w = wids[i];
                if (w == "" || !isdefined(e) || !isalive(e) || !isdefined(e.origin))
                    continue;
                org = e.origin;
                near_host = (distance(org, level.player.origin) <= 2500);
                near_peer = (has_peer && distance(org, peer_org) <= 2500);
                if (!near_host && !near_peer)
                    continue;
                yaw = 0;
                if (isdefined(e.angles))
                    yaw = int(e.angles[1]);
                while (yaw > 360)
                    yaw = yaw - 360;
                while (yaw < -360)
                    yaw = yaw + 360;
                if (isdefined(e.coop_psent))
                {
                    pyaw = int(e.coop_pyaw);
                    if (yaw < pyaw)
                        dy = pyaw - yaw;
                    else
                        dy = yaw - pyaw;
                    while (dy >= 360)
                        dy = dy - 360;
                    if (dy > 180)
                        dy = 360 - dy;
                    if (distance(e.coop_psent, org) < 12 && dy < 15 && gettime() - int(e.coop_ptime) < 2000)
                        continue;
                }
                coop_send_world_pos(w, org, yaw);
                e.coop_psent = org;
                e.coop_pyaw = yaw;
                e.coop_ptime = gettime();
                sent = sent + 1;
            }
        }
        // Stage 5, animation (independent of the position channel): the host ships the actor's animation words, the guest writes
        // them into its own (frozen) copy. Only actors this PC knows a world id for; the bridge skips unchanged words itself.
        if (won && coop_world_anim_on() && !coop_is_guest() && !coop_world_hybrid_on())   /* in hybrid the body animates itself: the host's words would fight it */
        {
            asent = 0;
            has_peer = (coop_peer_seq() > 0);
            peer_org = (0, 0, 0);
            if (has_peer)
                peer_org = coop_peer_state();
            for (i = 0; i < ents.size && asent < 40; i++)
            {
                e = ents[i];
                w = wids[i];
                if (w == "" || !isdefined(e) || !isalive(e))
                    continue;
                // the position channel's radius: do not spend bandwidth on actors neither player can see
                if (!isdefined(e.origin))
                    continue;
                if (distance(e.origin, level.player.origin) > 2500 && (!has_peer || distance(e.origin, peer_org) > 2500))
                    continue;
                coop_anim_send(w);
                asent = asent + 1;
            }
        }
        // Stage 5, enemy fire (host): report the damage its enemies deal to the guest's player. Range and a clear line of sight
        // from the enemy's eye to the partner; the rate is limited per actor. This is an approximation - the host cannot ask the
        // engine who fired - but it makes the guest's fight real instead of a shooting gallery.
        if (won && coop_world_fire_on() && !coop_is_guest())
        {
            pp = coop_peer_state();
            // dev: "set coop_dev_peer_at <world id>" pretends the partner stands at that actor, so the host fire pass can be
            // exercised on one PC without moving the player into the enemy's line of fire
            dv = getcvar("coop_dev_peer_at");
            if (dv != "" && isdefined(level.coop_went) && isdefined(level.coop_went[dv]) && isdefined(level.coop_went[dv].origin))
                pp = level.coop_went[dv].origin;
            fsent = 0;
            for (i = 0; i < ents.size && fsent < 8; i++)
            {
                e = ents[i];
                w = wids[i];
                if (w == "" || !isdefined(e) || !isalive(e) || !isdefined(e.origin))
                    continue;
                if (distance(e.origin, pp) > 1800)
                    continue;
                if (isdefined(e.coop_nextfire) && gettime() < e.coop_nextfire)
                    continue;
                if (!sighttracepassed(e.origin + (0, 0, 60), pp + (0, 0, 60), false, e))
                    continue;
                e.coop_nextfire = gettime() + 220 + randomint(180);
                coop_send_player_hit(w, 12 + randomint(10));
                fsent = fsent + 1;
            }
            if (fsent > 0)
                coop_dbg("COOPFIRE: sent " + fsent + " hit(s) to the partner");
        }
    }
}

coop_kill_recv()
{
    while (!isdefined(level.player))
        wait 0.1;
    if (!isdefined(level.coop_kpend))
    {
        level.coop_kpend = [];
        level.coop_kpendt = [];
    }
    for (;;)
    {
        wait 0.1;
        n = coop_kill_count();
        while (n > 0)
        {
            v = coop_pop_kill();
            kk = coop_kill_key();
            n = n - 1;
            kon = 0;
            if (getcvar("coop_keykill") == "on")
                kon = 1;
            if (kon && kk != "")
            {
                if (isdefined(level.coop_vkeys) && isdefined(level.coop_vkeys[kk]))
                {
                    ve = level.coop_vkeys[kk];
                    if (isdefined(ve) && !isdefined(ve.coop_remote))
                    {
                        ve.coop_remote = true;
                        ve notify("death");
                        coop_log("COOPVEH kill by key applied: " + kk);
                    }
                    continue;
                }
                // test: the kill names a single character: kill the living one with that key here (no distance, no position fallback)
                hits = 0;
                hit = undefined;
                ai = getaiarray("axis");
                for (i = 0; i < ai.size; i++)
                {
                    if (coop_npc_key(ai[i]) == kk)
                    {
                        hits++;
                        hit = ai[i];
                    }
                }
                if (hits == 1)
                {
                    hit.coop_remote = true;
                    hit dodamage(hit.health + 500, v);
                    coop_dbg("COOPKEY kill by key applied: " + kk);
                }
                else if (hits == 0)
                {
                    if (level.coop_kpend.size >= 40)
                        coop_dbg("COOPKEY kill by key dropped, pending list is full: " + kk);
                    else
                    {
                        level.coop_kpend[level.coop_kpend.size] = kk;
                        level.coop_kpendt[level.coop_kpendt.size] = gettime();
                        coop_dbg("COOPKEY kill by key waits, nobody with this key is alive here yet: " + kk);
                    }
                }
                else
                    coop_dbg("COOPKEY kill by key ambiguous here (" + hits + " alive with this key), nothing killed: " + kk);
                continue;
            }
            radius = 220;
            test = 0;
            if (v[0] == 0 && v[1] == 0 && v[2] == 0)
            {
                v = level.player.origin;
                radius = 2500;
                test = 1;
            }
            if (coop_peer_solo() && !test)
                continue;
            best = undefined;
            bd = radius;
            ai = getaiarray("axis");
            for (i = 0; i < ai.size; i++)
            {
                d = distance(ai[i].origin, v);
                if (d < bd)
                {
                    bd = d;
                    best = ai[i];
                }
            }
            if (isdefined(best))
            {
                best.coop_remote = true;
                best dodamage(best.health + 500, v);
            }
        }
    }
}
"@
# heartbeat: the bridge sends a packet every 40 ms even when the peer stands still, so coop_peer_seq() not changing for 5 s means the link is
# gone: the puppet is hidden (reversible, no respawn) and shown again when packets return
$net7Body = $net7Body -replace '(?m)^(\s*)(lastx = rx;)(\r?\n\s*lasty = ry;\r?\n\s*still = 0;\r?\n\s*i = 0;)', "`$1lastsq = coop_peer_seq();`n`$1quiet = 0;`n`$1hidden = 0;`n`$1`$2`$3"
$net7Body = $net7Body -replace '(?m)^(\s*)ry = pv\[1\];(\r?\n\s*\r?\n\s*if \(rx != lastx)', "`$1ry = pv[1];`n`$1if (isdefined(level.coop_rhine_hide) || isdefined(puppet.coop_near_hid))`n`$1{`n`$1    puppet hide();`n`$1    if (isdefined(puppet.coop_b))`n`$1        puppet.coop_b hide();`n`$1}`n`$1sq = coop_peer_seq();`n`$1if (sq != lastsq)`n`$1{`n`$1    lastsq = sq;`n`$1    quiet = 0;`n`$1    if (hidden)`n`$1    {`n`$1        if (!isdefined(level.coop_rhine_hide) && !isdefined(puppet.coop_near_hid))`n`$1        {`n`$1            if (isdefined(puppet.coop_p2) && puppet.coop_p2 != 0 && isdefined(puppet.coop_b))`n`$1                puppet.coop_b show();`n`$1            else`n`$1                puppet show();`n`$1        }`n`$1        hidden = 0;`n`$1        iprintln(`"COOPN peer is back`");`n`$1    }`n`$1}`n`$1else`n`$1{`n`$1    quiet = quiet + 1;`n`$1    if (quiet == 100 && !hidden)`n`$1    {`n`$1        puppet hide();`n`$1        if (isdefined(puppet.coop_b))`n`$1            puppet.coop_b hide();`n`$1        hidden = 1;`n`$1        iprintln(`"COOPN peer lost`");`n`$1    }`n`$1}`$2"

$net7Body = $net7Body -replace 'lastsq = coop_peer_seq\(\);', "lastsq = coop_peer_seq();`n    lastst = 0;"
$net7Body = $net7Body -replace 'if \(rx != lastx \|\| ry != lasty\)', "pst = coop_peer_stance() % 8;`n        go = 0;`n        if (rx != lastx || ry != lasty || pst >= 3 || lastst >= 3)`n            go = 1;`n        lastst = pst;`n        if (go)"

$coop = if ($Probe -eq 'puppet') { $puppetBody }
        elseif ($Probe -eq 'follow') { $followBody }
        elseif ($Probe -eq 'char') { $charBody }
        elseif ($Probe -eq 'net') { $netBody }
        elseif ($Probe -eq 'net2') { $net2Body }
        elseif ($Probe -eq 'net3') { $net3Body }
        elseif ($Probe -eq 'net4') { $net4Body }
        elseif ($Probe -eq 'net5') { $net5Body }
        elseif ($Probe -eq 'net6') { $net6Body }
        elseif ($Probe -eq 'net7') { $net7Body }
        else { $probeBody }
Write-Host "probe variant: $Probe"

# Diagnostic lines ("COOPT shot ...", "COOPN ...") reach console.log through iprintln, which also prints them on the
# player's screen. In the shipped mod they are silent: with the test switch coop_debug 1 coop_dbg writes a "script: ..." line to coop5.log (never to the screen).
if ($Probe -eq 'net7') {
    $coop = $coop -replace 'iprintln\("COOP', 'coop_dbg("COOP'
    $coop += @"

coop_dbg(msg)
{
    if (getcvarint("coop_debug") == 1)
        coop_log(msg);
}
"@
}

$final = $patched + $coop

# every playable single-player level (not movies, slideshows, credits)
$allLevels = @('88ridge','beltot','bergstein','breakout','cityhall','crossroads','decoytown','decoytrenches','demolition','downtown_assault','downtown_sniper','duhoc_assault','duhoc_defend','elalamein','eldaba','hill400_assault','hill400_defend','libya','matmata','moscow','newvillers','rhine','silotown_assault','tankhunt','toujane','toujane_ride','trainyard')
if ($Levels -contains 'all') { $Levels = $allLevels }
$entries = [ordered]@{}
$entries[$Level] = $final
foreach ($lv in $Levels) {
    if ($lv -eq $Level) { continue }
    $o = Get-FromIwd $GameDir "maps/$lv.gsc"
    $m = [regex]::Match($o, '(?m)^main\s*\(\s*\)')
    if (-not (RequirePatch $m.Success "maps/$lv.gsc: no main() to wrap")) { continue }
    $lvCode = $o.Remove($m.Index, $m.Length).Insert($m.Index, 'coop_orig_main()')
    if ($lv -eq 'rhine') {
        $lvCode = $lvCode -replace 'coop_orig_main\(\)\s*\{', "coop_orig_main()`n{`n`tlevel.coop_rhine_hide = true;"
        $rm = [regex]::Match($lvCode, 'level\.buffalo\s+useby\s*\(\s*level\.player\s*\)\s*;')
        if (RequirePatch $rm.Success "maps/rhine.gsc: level.buffalo useby (level.player) not found") {
            $rhineHook = @"
	level.buffalo useby (level.player);
	level thread coop_rhine_hide_puppet();
"@
            $lvCode = $lvCode.Remove($rm.Index, $rm.Length).Insert($rm.Index, $rhineHook)
            $lvCode += @'

coop_rhine_hide_puppet()
{
	if (isdefined(level.buffalo))
		level.buffalo waittill("reached_end_node");
	while (coop_peer_stance() == 4)
		wait 0.1;
	if (isdefined(level.buffalo))
		level.buffalo notsolid();
	for (;;)
	{
		if (coop_peer_stance() == 4)
		{
			level.coop_rhine_hide = true;
		}
		else if (isdefined(level.coop_rhine_hide))
		{
			level.coop_rhine_hide = undefined;
			if (isdefined(level.coop_puppet))
			{
				p = level.coop_puppet;
				if (isdefined(p.coop_p2) && p.coop_p2 != 0 && isdefined(p.coop_b))
					p.coop_b show();
				else
					p show();
			}
		}
		wait 0.1;
	}
}
'@
        }
    }
    elseif ($lv -eq 'decoytown' -or $lv -eq 'toujane_ride') {
        $lvCode = $lvCode -replace 'coop_orig_main\(\)\s*\{', "coop_orig_main()`n{`n`tlevel thread coop_decoytown_hide_puppet();"
        $lvCode += @'

coop_decoytown_hide_puppet()
{
	for (;;)
	{
		if (coop_peer_stance() == 4)
		{
			level.coop_rhine_hide = true;
		}
		else if (isdefined(level.coop_rhine_hide))
		{
			level.coop_rhine_hide = undefined;
			if (isdefined(level.coop_puppet))
			{
				p = level.coop_puppet;
				if (isdefined(p.coop_p2) && p.coop_p2 != 0 && isdefined(p.coop_b))
					p.coop_b show();
				else
					p show();
			}
		}
		wait 0.1;
	}
}
'@
    }
    elseif ($lv -eq 'duhoc_assault') {
        $lvCode = $lvCode -replace 'coop_orig_main\(\)\s*\{', "coop_orig_main()`n{`n`tlevel.coop_rhine_hide = true;`n`tlevel thread coop_duhoc_hide_puppet();"
        $lvCode += @'

coop_duhoc_hide_puppet()
{
	while (!isdefined(level.player))
		wait 0.1;
	// Wait until local player gets a weapon after the medic intro sequence
	while (level.player getcurrentweapon() == "none" || level.player getcurrentweapon() == "")
		wait 0.1;
	// Also wait until the partner has a weapon (not still in boat/medic intro)
	while (coop_peer_weapon() == 0)
		wait 0.1;
	level.coop_rhine_hide = undefined;
	if (isdefined(level.coop_puppet))
	{
		p = level.coop_puppet;
		if (isdefined(p.coop_p2) && p.coop_p2 != 0 && isdefined(p.coop_b))
			p.coop_b show();
		else
			p show();
	}
}
'@
    }
    elseif ($lv -eq 'matmata' -or $lv -eq 'toujane' -or $lv -eq 'eldaba') {
        $lvCode = $lvCode -replace 'coop_orig_main\(\)\s*\{', "coop_orig_main()`n{`n`tlevel.coop_rhine_hide = true;`n`tlevel thread coop_intro_unlink_unhide();"
        $lvCode = $lvCode -replace 'level\.player\s+unlink\s*\(\s*\)\s*;', "level.player unlink(); level.coop_unlinked = true;"
        $lvCode += @'

coop_intro_unlink_unhide()
{
	while (!isdefined(level.coop_unlinked))
		wait 0.1;
	while (coop_peer_stance() == 4)
		wait 0.1;
	level.coop_rhine_hide = undefined;
	if (isdefined(level.coop_puppet))
	{
		p = level.coop_puppet;
		if (isdefined(p.coop_p2) && p.coop_p2 != 0 && isdefined(p.coop_b))
			p.coop_b show();
		else
			p show();
	}
}
'@
    }
    elseif ($lv -eq 'demolition') {
        $lvCode = $lvCode -replace 'coop_orig_main\(\)\s*\{', "coop_orig_main()`n{`n`tlevel thread coop_demolition_got_tnt_sync();"
        $lvCode = $lvCode -replace 'level\.totaltnt\+\+;\r?\n\s*trigger waittill \("trigger"\);', "level.totaltnt++;`n`ttrigger thread coop_demolition_tnt_recv(position);`n`ttrigger waittill (`"trigger`");`n`tif (!isdefined(trigger.coop_remote))`n`t`tmaps\_utility::flag_set(`"coop_tnt_`" + position);"
        $lvCode += @'

coop_demolition_got_tnt_sync()
{
	while (!isdefined(level.flag) || !isdefined(level.flag["tnt_objective"]))
		wait 0.2;
	maps\_utility::flag_wait("tnt_objective");
	if (isdefined(level.flag["player_got_explosives"]) && !level.flag["player_got_explosives"])
		maps\_utility::flag_set("player_got_explosives");
}

coop_demolition_tnt_recv(pos)
{
	self endon("death");
	self endon("trigger");
	fk = "coop_tnt_" + pos;
	if (!isdefined(level.flag) || !isdefined(level.flag[fk]))
		maps\_utility::flag_init(fk);
	maps\_utility::flag_wait(fk);
	self.coop_remote = 1;
	self notify("trigger", level.player);
}
'@
    }
    $entries[$lv] = $lvCode + $coop
}
# the stock maps/_utility.gsc with two hooks: flag_set reports a new flag to the partner (coop_flag_local), flag_clear marks it as a toggle
$util = Get-FromIwd $GameDir "maps/_utility.gsc"
$um = [regex]::Match($util, '(?s)flag_set\s*\(msg\)\s*\{\s*level\.flag\[msg\]\s*=\s*true;\s*level notify\s*\(msg\);')
$uc = [regex]::Match($util, '(?s)flag_clear\s*\(msg\)\s*\{\s*level\.flag\[msg\]\s*=\s*false;\s*level notify\s*\(msg\);')
if (RequirePatch ($um.Success -and $uc.Success) "maps/_utility.gsc: flag_set/flag_clear not found (the flag mirror and the shared mission failure would be missing)") {
    $util = $util.Insert($uc.Index + $uc.Length, "`n`tcoop_flag_cleared(msg);")
    $util = $util.Insert($um.Index + $um.Length, "`n`tcoop_flag_local(msg);")
    $util += @"

coop_flag_local(msg)
{
	if (getcvar("coop_flags") == "off")
		return;
	if (isdefined(level.coop_flr) && isdefined(level.coop_flr[msg]))
		return;
	if (isdefined(level.coop_flbad) && isdefined(level.coop_flbad[msg]))
		return;
	coop_send_flag(msg);
}

coop_flag_cleared(msg)
{
	if (!isdefined(level.coop_flbad))
		level.coop_flbad = [];
	level.coop_flbad[msg] = 1;
}
"@
    # a mission FAILED by its script (a protected ally died, an objective timer ran out, an ally was shot): the engine reloads only this PC. The partner is
    # told with the same event as a death (he is killed by the script, both load the shared checkpoint).
    $uf = [regex]::Match($util, '(?s)missionFailedWrapper\s*\(\s*\)\s*\{\s*if\s*\(\s*level\.missionfailed\s*\)\s*return;\s*level\.missionfailed\s*=\s*true;')
    if (RequirePatch $uf.Success "maps/_utility.gsc: missionFailedWrapper not found (a failed mission would reload only one PC)") {
        $util = $util.Insert($uf.Index + $uf.Length, "`n`tcoop_mission_failed();")
        $util += @"

coop_mission_failed()
{
	if (!isdefined(level.coop_evc))
		return;
	if (isdefined(level.coop_induced))
		return;
	level.coop_failreq = 1;
	coop_send_flag("coop_missionfailed");
	coop_log("COOPFAIL the mission failed here: the partner is told (the same event as a death)");
}
"@
    }
    $entries['_utility'] = $util
}
# the stock maps/_endmission.gsc: with a linked partner the next mission is the NEXT ONE IN THE CAMPAIGN ORDER, not the one the profile says is unfinished. Each PC chooses
# from its own profile (cvar mis_difficulty), so after a mission one PC went to another mission than the other, missions were skipped and some were played again.
$em = Get-FromIwd $GameDir "maps/_endmission.gsc"
$emA = [regex]::Match($em, '(?s)getNextMissionIndex\s*\(\s*missionIndex\s*\)\s*\{')
$emB = [regex]::Match($em, '(?s)getNextLevelIndex\s*\(\s*\)\s*\{')
if (RequirePatch ($emA.Success -and $emB.Success -and $emB.Index -gt $emA.Index) "maps/_endmission.gsc: getNextMissionIndex / getNextLevelIndex not found (the next mission would be chosen by each PC's profile)") {
    $em = $em.Insert($emB.Index + $emB.Length, "`n`tif ( coop_link_active() )`n`t`treturn ( 0 );")
    $em = $em.Insert($emA.Index + $emA.Length, "`n`tif ( coop_link_active() && ( missionIndex + 1 ) < level.missionSettings.size )`n`t`treturn ( missionIndex + 1 );")
    $entries['_endmission'] = $em
}
Write-Host ("levels in the mod: " + ($entries.Keys -join ' '))

$modDir = Join-Path $TestDir 'mods\coop'
New-Item -ItemType Directory -Force -Path $modDir | Out-Null
$iwdPath = Join-Path $modDir "z_coop$Suffix.iwd"
if (Test-Path $iwdPath) { Remove-Item $iwdPath -Force }

# Two delivery options, same payload:
#   1. mods\coop\z_coop.iwd  + `+set fs_game mods/coop`   (needs launch arguments)
#   2. main\zz_coop.iwd       - an archive loaded after the stock iw_*.iwd, so its
#      maps/<level>.gsc overrides the stock one with no cvars and no arguments at all.
#      The game sorts main\*.iwd by name, so "zz_" must stay last alphabetically.
function Write-Iwd([string]$path, $entries) {
    $zip = [IO.Compression.ZipFile]::Open($path, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($k in $entries.Keys) {
            $entry = $zip.CreateEntry("maps/$k.gsc", [IO.Compression.CompressionLevel]::Optimal)
            $s = $entry.Open()
            $w = New-Object IO.StreamWriter($s, (New-Object Text.UTF8Encoding($false)))
            $w.Write($entries[$k]); $w.Flush(); $w.Close()
        }
        # extra files (the in-game menu: ui/main.menu, ui/menus.txt, ui/coop.menu), stored at their relative path
        if ($script:ExtraDir) {
            Get-ChildItem $script:ExtraDir -Recurse -File | ForEach-Object {
                $rel = $_.FullName.Substring($script:ExtraDir.Length).TrimStart('\') -replace '\\', '/'
                $x = $zip.CreateEntry($rel, [IO.Compression.CompressionLevel]::Optimal)
                $xs = $x.Open()
                $bytes = [IO.File]::ReadAllBytes($_.FullName)
                $xs.Write($bytes, 0, $bytes.Length); $xs.Close()
            }
        }
    } finally { $zip.Dispose() }
}

# net5 (the release) carries the in-game Co-op menu: the CO-OP button in the main menu and its screen, patched from
# the game's own menu files by tools\patch_menu.py (every anchor asserted: a changed stock file fails the build)
$script:ExtraDir = $null
if ($Probe -eq 'net5' -or $Probe -eq 'net6' -or $Probe -eq 'net7') {
    $menuOut = Join-Path $env:TEMP ("cod2coop-menu-" + [Guid]::NewGuid().ToString('N'))
    $pmArgs = @(); if ($MainMenuOnly) { $pmArgs += '--mainonly' }
    . (Join-Path $PSScriptRoot 'patch_menu.ps1')
    Invoke-PatchMenu -Game $GameDir -Out $menuOut -MainOnly ([bool]$MainMenuOnly)
    # the CO-OP screen texts are NOT in this archive: main\zz_coop_lang.iwd carries the file of the game's language (tools\make_lang_iwd.py)
    if (-not $Install) {
        # the dev path used to call the python writer before <TestDir>\main existed: FileNotFoundError,
        # a traceback on stderr, and the build still exited 0 with no language archive
        New-Item -ItemType Directory -Force -Path (Join-Path $TestDir 'main') | Out-Null
        & python -I (Join-Path $PSScriptRoot 'make_lang_iwd.py') $GameDir $TestDir
        if ($LASTEXITCODE -ne 0) { throw "make_lang_iwd.py failed (exit $LASTEXITCODE): the language archive was not written" }
    }
    # the own animation tree of the puppet (stock xanim clips, our own list: prone, crawl, rechamber, jump ... inside the engine's limit of 32 top-level nodes)
    New-Item -ItemType Directory -Force -Path (Join-Path $menuOut 'animtrees') | Out-Null
    Copy-Item (Join-Path $PSScriptRoot 'animtrees\coop_puppet.atr') (Join-Path $menuOut 'animtrees\coop_puppet.atr')
    if ($Bank2) { Copy-Item (Join-Path $PSScriptRoot 'animtrees\coop_puppet2.atr') (Join-Path $menuOut 'animtrees\coop_puppet2.atr') }
    # Embedded 8-direction grenade pointer assets (images + materials) so CoD2Coop.exe is self-contained on guest PCs
    $gptrB64 = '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'
    $gptrZip = [System.IO.Path]::GetTempFileName()
    try {
        [System.IO.File]::WriteAllBytes($gptrZip, [Convert]::FromBase64String($gptrB64))
        [System.IO.Compression.ZipFile]::ExtractToDirectory($gptrZip, $menuOut)
    } finally {
        Remove-Item $gptrZip -Force -ErrorAction SilentlyContinue
    }
    # dev: the level stops on the mission briefing and waits for a click. The stock ui/pregame.menu runs
    # 'uiScript playerstart' from the full-screen button's action; this override does the same in onOpen, so the
    # mission starts as soon as the screen appears. Not in the release: -SkipBriefing only.
    if ($SkipBriefing) {
        $pf = Join-Path $PSScriptRoot 'modfiles\ui\pregame.menu'
        if (-not (Test-Path $pf)) { throw "SkipBriefing: $pf is missing" }
        New-Item -ItemType Directory -Force -Path (Join-Path $menuOut 'ui') | Out-Null
        Copy-Item $pf (Join-Path $menuOut 'ui\pregame.menu') -Force
        Write-Host ("skip-briefing: ui/pregame.menu override added (" + (Get-Item $pf).Length + " bytes)")
    }   # the second tree (bank 2 test, dev only)
    $script:ExtraDir = $menuOut
}

if ($Probe -eq 'net7' -and $Bank2) {
    $bank2gsc = @'
#using_animtree("coop_puppet2");

setup(ent)
{
    ent useAnimTree(#animtree);
}

play(ent, id)
{
    // the pistol clips of the game's own soldiers (generic_human): the pt_ clips belong to the player-body skeleton and stand tilted on the puppet
    if (id == 1)
        ent setflaggedanimknobrestart("coop_p2", %pistol_crouchaim_idle, 1, 0.2, 1);
    else if (id == 3)
        ent setflaggedanimknobrestart("coop_p2", %pistol_crouch_reload, 1, 0.1, 1);
    else if (id == 4)
        ent setflaggedanimknobrestart("coop_p2", %boat_pistol_stand_idle, 1, 0.2, 1);
    else if (id == 5)
        ent setflaggedanimknobrestart("coop_p2", %pistol_stand_reload, 1, 0.1, 1);
    else if (id == 6)
        ent setflaggedanimknobrestart("coop_p2", %pistol_crouchrun_loop_forward_1, 1, 0.2, 1);
    else if (id == 7)
        ent setflaggedanimknobrestart("coop_p2", %pistol_crouchshoot_straight, 1, 0.05, 1);
    else if (id == 8)
        ent setflaggedanimknobrestart("coop_p2", %pistol_standshoot_straight, 1, 0.05, 1);
    // a mounted machine gun (the gunner clips of the game's own AI): stand and prone, aim and fire
    else if (id == 9)
        ent setflaggedanimknobrestart("coop_p2", %standmg42gunner_aim_forward_breathingidle, 1, 0.2, 1);
    else if (id == 10)
        ent setflaggedanimknobrestart("coop_p2", %standmg42gunner_fire_forward_level, 1, 0.05, 1);
    else if (id == 11)
        ent setflaggedanimknobrestart("coop_p2", %pronemg42gunner_aim_forward_level, 1, 0.2, 1);
    else if (id == 12)
        ent setflaggedanimknobrestart("coop_p2", %pronemg42gunner_fire_forward_level, 1, 0.05, 1);
    else if (id == 13)
        ent setflaggedanimknobrestart("coop_p2", %death_stand_dropinplace, 1, 0.1, 1);
    else if (id == 14)
        ent setflaggedanimknobrestart("coop_p2", %melee_right2left, 1, 0.08, 1);
    else if (id == 15)
        ent setflaggedanimknobrestart("coop_p2", %melee_pistol_3, 1, 0.08, 1);
}

length(id)
{
    if (id == 3)
        return int(getanimlength(%pistol_crouch_reload) * 1000);
    if (id == 5)
        return int(getanimlength(%pistol_stand_reload) * 1000);
    if (id == 6)
        return int(getanimlength(%pistol_crouchrun_loop_forward_1) * 1000);
    if (id == 14)
        return int(getanimlength(%melee_right2left) * 1000);
    if (id == 15)
        return int(getanimlength(%melee_pistol_3) * 1000);
    return 600000;
}
'@
    $entries['coop_anims2'] = $bank2gsc
}
# The animation budget is per TREE, and scripts that declare the SAME #using_animtree share one budget: a test on
# 2026-11-20 put 28 + 12 names on one tree, the engine answered "Cannot dynamically use an anim tree of size
# greater than 32" and the puppet went to T-pose, while a second tree (coop_puppet2, animtrees\coop_puppet2.atr)
# had its own budget (docs/BUGS.md). So: count per script file, per tree - plus the union of the level script and
# maps\coop_anims2.gsc, because those two are compiled into one script space and would share a tree.
function Get-TreeNames([string]$text) {
    $sets = @{}
    $ms = [regex]::Matches($text, '#using_animtree\(\s*"([^"]+)"\s*\)')
    $cuts = @([pscustomobject]@{ idx = 0; tree = '(none)' })
    foreach ($m in $ms) { $cuts += [pscustomobject]@{ idx = $m.Index + $m.Length; tree = $m.Groups[1].Value } }
    for ($i = 0; $i -lt $cuts.Count; $i++) {
        $start = $cuts[$i].idx
        $end = if ($i + 1 -lt $cuts.Count) { $cuts[$i + 1].idx } else { $text.Length }
        if ($end -le $start) { continue }
        $body = [regex]::Replace($text.Substring($start, $end - $start), '#using_animtree\(\s*"[^"]+"\s*\)', '')
        $tree = $cuts[$i].tree
        if (-not $sets.ContainsKey($tree)) { $sets[$tree] = New-Object 'System.Collections.Generic.HashSet[string]' }
        foreach ($n in [regex]::Matches($body, '%([A-Za-z][A-Za-z0-9_]*)')) { [void]$sets[$tree].Add($n.Groups[1].Value) }
    }
    return $sets
}
$budget = 28
$over = @()
$maxPerTree = @{}
foreach ($kv in $entries.GetEnumerator()) {
    $sets = Get-TreeNames ([string]$kv.Value)
    foreach ($t in $sets.Keys) {
        $n = $sets[$t].Count
        if (-not $maxPerTree.ContainsKey($t) -or $n -gt $maxPerTree[$t]) { $maxPerTree[$t] = $n }
        if ($n -gt $budget) { $over += ("{0}:{1}={2}" -f $kv.Key, $t, $n) }
    }
}
# the level script and maps\coop_anims2.gsc are compiled together: one tree shared by both is one budget
if ($entries.Contains('coop_anims2') -and $entries.Contains($Level)) {
    $a = Get-TreeNames ([string]$entries[$Level]); $b = Get-TreeNames ([string]$entries['coop_anims2'])
    foreach ($t in $b.Keys) {
        $u = New-Object 'System.Collections.Generic.HashSet[string]'
        if ($a.ContainsKey($t)) { foreach ($x in $a[$t]) { [void]$u.Add($x) } }
        foreach ($x in $b[$t]) { [void]$u.Add($x) }
        if ($u.Count -gt $budget) { $over += ("{0}+coop_anims2:{1}={2}" -f $Level, $t, $u.Count) }
    }
}
$report = ($maxPerTree.Keys | Sort-Object | ForEach-Object { "{0}={1}" -f $_, $maxPerTree[$_] }) -join ' '
Write-Host ("animation names per script, per tree: {0} (limit {1})" -f $report, $budget)
if ($over.Count) {
    throw ("an animation tree is over the limit of {0} names (the engine refuses a dynamic tree above 32 and the puppet goes to T-pose): {1}" -f $budget, ($over -join ', '))
}

try {
    Write-Iwd $iwdPath $entries

    $mainIwd = Join-Path $TestDir "main\zz_coop$Suffix.iwd"
    New-Item -ItemType Directory -Force -Path (Split-Path $mainIwd) | Out-Null   # the installer builds into a fresh folder
    if (Test-Path $mainIwd) {
        try { Remove-Item $mainIwd -Force }
        catch {
            Write-Warning "cannot replace $mainIwd (the game holds it open); build with a new -Suffix instead"
            throw
        }
    }
    Write-Iwd $mainIwd $entries
} finally {
    if ($script:ExtraDir) { Remove-Item $script:ExtraDir -Recurse -Force -ErrorAction SilentlyContinue }   # the scratch menu files
}

$sha = (Get-FileHash $iwdPath -Algorithm SHA256).Hash
Write-Host "mod iwd: $iwdPath"
Write-Host "size:    $((Get-Item $iwdPath).Length) bytes"
Write-Host "sha256:  $sha"
Write-Host "game:    $((Get-FileHash (Join-Path $GameDir 'CoD2SP_s.exe') -Algorithm SHA256).Hash)"

# steam_appid.txt lets the CEG wrapper accept a start outside the Steam client.
if (-not $Install) {
    Set-Content -Path (Join-Path $TestDir 'steam_appid.txt') -Value '2630' -Encoding ASCII
    Write-Host "steam_appid.txt written"
}
