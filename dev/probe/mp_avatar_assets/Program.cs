using CATHODE;
using CATHODE.Scripting;
using CathodeLib;
using System.Buffers.Binary;

bool inspectOnly = args.Length is 3 or 4 && args[1] == "--inspect";
if (args.Length != 4 && !inspectOnly)
    throw new ArgumentException("Expected game directory, source level, target level, and a new staging directory, or game directory, --inspect, level, and optional staged commands path");

string game = Path.GetFullPath(args[0]);
string output = inspectOnly ? "" : Path.GetFullPath(args[3]);
bool verifyOnly = args[1] == "--verify";
if ((!verifyOnly && Directory.Exists(output)) || output.StartsWith(game + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase))
    throw new ArgumentException("Use a new staging directory outside the game installation");
string env = Path.Combine(game, "DATA", "ENV");
var global = new Global(Path.Combine(env, "GLOBAL"), new PAK2(Path.Combine(game, "DATA", "GLOBAL", "ANIMATION.PAK")));
string targetPath = Path.Combine(env, "PRODUCTION", args[2]);
var target = new Level(targetPath, global);
if (inspectOnly)
{
    var commands = args.Length == 4
        ? new Commands(args[3], new EnvironmentAnimations(
            Path.Combine(targetPath, "WORLD", "ENVIRONMENT_ANIMATION.DAT"), global.AnimationStrings_Debug),
            target.CollisionMaps, target.RenderableElements)
        : target.Commands;
    foreach (var name in new[] { "DisplayModel:TAYLOR", "DisplayModel:TAYLOR_GP", "DisplayModel:TAYLOR_MP_CLEAN" })
    {
        var entry = commands.Entries.SingleOrDefault(item => item.name == name);
        Console.WriteLine(name);
        if (entry == null) continue;
        foreach (var entity in entry.functions)
        {
            if (entity.GetParameter("resource")?.content is not cResource binding) continue;
            foreach (var resource in binding.value.Where(item => item.resource_type == ResourceType.RENDERABLE_INSTANCE))
            {
                Console.WriteLine($"  {entity.shortGUID}: {resource.RenderableInstance.Count} renderables");
                foreach (var renderable in resource.RenderableInstance)
                {
                    if (renderable.Material is not { } material) continue;
                    var textures = material.TextureReferences.Select(reference => reference.Texture?.Name).OfType<string>();
                    var lodMaterials = renderable.LODs.Select(lod => lod.Material?.Name ?? "<missing>");
                    Console.WriteLine($"    {material.Name} [{string.Join(", ", lodMaterials)}]: {string.Join(", ", textures)}");
                }
            }
        }
    }
    return;
}
if (verifyOnly)
{
    VerifyPackage(target, global, targetPath, output);
    return;
}
var source = new Level(Path.Combine(env, "PRODUCTION", args[1]), global);
const string modelName = "DisplayModel:TAYLOR_GP";
var display = source.Commands.Entries.Single(entry => entry.name == modelName);
if (target.Commands.GetComposite(display.shortGUID) != null)
    throw new InvalidOperationException("The destination already contains the Taylor display composite");
var taylor = source.Commands.Entries.Single(entry => entry.name.EndsWith(@"\ACTORS\TAYLOR", StringComparison.OrdinalIgnoreCase))
    .functions.Single(entity => entity.GetParameter("display_model") != null);

var models = new Dictionary<Models.CS2, Models.CS2>(ReferenceEqualityComparer.Instance);
int originalCollisions = target.WeightedCollisions.Entries.Count;
int originalMorphs = target.MorphTargetDB.Entries.Count;
foreach (var entity in display.functions)
{
    var binding = (cResource)entity.GetParameter("resource").content;
    foreach (var resource in binding.value)
    {
        switch (resource.resource_type)
        {
            case ResourceType.ANIMATED_MODEL:
                int animationIndex = target.EnvironmentAnimations.Entries.Max(entry => entry.ResourceIndex) + 1;
                var animation = target.EnvironmentAnimations.ImportEntry(resource.AnimatedModel);
                animation.ResourceIndex = animationIndex;
                resource.AnimatedModel = animation;
                break;
            case ResourceType.RENDERABLE_INSTANCE:
                resource.RenderableInstance = ImportRenderables(resource.RenderableInstance);
                break;
            default:
                throw new InvalidOperationException($"Unexpected Taylor resource {resource.resource_type}");
        }
    }
}
target.Commands.Entries.Add(display);

var avatarId = new ShortGuid(0xB498B7BDu);
var existingBody = target.Commands.Entries.SingleOrDefault(entry => entry.functions_dictionary.ContainsKey(avatarId));
var root = target.Commands.EntryPoints[0];
var body = existingBody ?? new Composite(@"PLAYABLE_ALIEN\MULTIPLAYER\TAYLOR");
var avatar = new FunctionEntity(FunctionType.Character) { shortGUID = avatarId };
foreach (var parameter in taylor.parameters)
    avatar.AddParameter(parameter.name, parameter.content);
avatar.AddParameter("display_model", new cString("TAYLOR_GP"));
avatar.AddParameter("name", new cString("PLAYABLE_ALIEN_MP_TAYLOR"));
if (existingBody is null)
{
    body.shortGUID = ShortGuidUtils.Generate(body.name);
    body.AddFunction(avatar);
    target.Commands.Entries.Add(body);
    root.AddFunction(new FunctionEntity(body) { shortGUID = ShortGuidUtils.Generate("PlayableAlienMpTaylorPlacement") });
}
else
{
    var previousAvatar = body.functions_dictionary[avatarId];
    if (previousAvatar.function.AsUInt32 != (uint)FunctionType.Character ||
        !root.functions.Any(entity => entity.function == body.shortGUID))
        throw new InvalidDataException("Existing avatar slot is not a native Character in a root placement");
    avatar.childLinks.AddRange(previousAvatar.childLinks);
    body.functions_dictionary[avatarId] = avatar;
}

var files = new List<(CathodeFile Data, string Path)>
{
    (target.Textures, "RENDERABLE/LEVEL_TEXTURES.ALL.PAK"),
    (target.Shaders, "RENDERABLE/LEVEL_SHADERS_DX11.PAK"),
};
if (target.WeightedCollisions.Entries.Count != originalCollisions) files.Add((target.WeightedCollisions, "WORLD/COLLISION.BIN"));
if (target.MorphTargetDB.Entries.Count != originalMorphs) files.Add((target.MorphTargetDB, "WORLD/MORPH_TARGET_DB.BIN"));
files.AddRange([
    (target.Materials, "RENDERABLE/LEVEL_MODELS.MTL"),
    (target.Models, "RENDERABLE/LEVEL_MODELS.PAK"),
    (target.RenderableElements, "WORLD/REDS.BIN"),
    (target.EnvironmentAnimations, "WORLD/ENVIRONMENT_ANIMATION.DAT"),
    (target.Commands, "WORLD/COMMANDS.PAK"),
]);
Directory.CreateDirectory(Path.Combine(output, "WORLD"));
Directory.CreateDirectory(Path.Combine(output, "RENDERABLE"));
foreach (var file in files)
{
    if (!file.Data.Loaded || !file.Data.Save(Path.Combine(output, file.Path), false))
        throw new IOException($"Could not stage {file.Path}");
    Console.WriteLine($"Staged {file.Path}");
}

RestoreNativeInstanceRanges(Path.Combine(targetPath, "WORLD/COMMANDS.PAK"), Path.Combine(output, "WORLD/COMMANDS.PAK"), existingBody is null);
VerifyPackage(target, global, targetPath, output);

static void VerifyPackage(Level target, Global global, string targetPath, string output)
{
    string Staged(string path) => Path.Combine(output, path);
    string Original(string path) => Path.Combine(targetPath, path);
    string StagedOrOriginal(string path) => File.Exists(Staged(path)) ? Staged(path) : Original(path);
    const string modelTable = "RENDERABLE/MODELS_LEVEL.BIN";
    uint originalModelRecords = ModelRecordCount(Original(modelTable));
    uint stagedModelRecords = ModelRecordCount(Staged(modelTable));
    if (stagedModelRecords < originalModelRecords)
        throw new InvalidDataException($"Native model table lost records ({originalModelRecords} -> {stagedModelRecords})");
    var stagedTextures = new Textures(Staged("RENDERABLE/LEVEL_TEXTURES.ALL.PAK"));
    var stagedShaders = new Shaders(Staged("RENDERABLE/LEVEL_SHADERS_DX11.PAK"));
    var stagedCollisions = new Collisions(StagedOrOriginal("WORLD/COLLISION.BIN"));
    var stagedMorphs = new MorphTargets(StagedOrOriginal("WORLD/MORPH_TARGET_DB.BIN"));
    var stagedMaterials = new Materials(Staged("RENDERABLE/LEVEL_MODELS.MTL"), global.Textures, stagedTextures, stagedShaders);
    var stagedModels = new Models(Staged("RENDERABLE/LEVEL_MODELS.PAK"), stagedMaterials, stagedCollisions, stagedMorphs);
    var stagedRenderables = new RenderableElements(Staged("WORLD/REDS.BIN"), stagedModels, stagedMaterials);
    var stagedAnimations = new EnvironmentAnimations(Staged("WORLD/ENVIRONMENT_ANIMATION.DAT"), global.AnimationStrings_Debug);
    var stagedCommands = new Commands(Staged("WORLD/COMMANDS.PAK"), stagedAnimations, target.CollisionMaps, stagedRenderables);
    var stagedDisplay = stagedCommands.GetComposite(new ShortGuid(0x5B283D7Fu));
    var slotId = new ShortGuid(0xB498B7BDu);
    var stagedBody = stagedCommands.Entries.SingleOrDefault(entry => entry.functions_dictionary.ContainsKey(slotId));
    var stagedAvatar = stagedBody?.functions_dictionary[slotId];
    if (stagedDisplay?.functions.Count != 17 || stagedBody == null ||
        (stagedAvatar?.GetParameter("display_model")?.content as cString)?.value != "TAYLOR_GP" ||
        !stagedCommands.EntryPoints[0].functions.Any(entity => entity.function == stagedBody.shortGUID))
        throw new InvalidDataException("Staged Taylor avatar or its display composite failed validation");

    foreach (var resource in stagedDisplay.functions.SelectMany(entity => ((cResource)entity.GetParameter("resource").content).value))
    {
        bool resolved = resource.resource_type switch
        {
            ResourceType.ANIMATED_MODEL => resource.AnimatedModel != null,
            ResourceType.RENDERABLE_INSTANCE => resource.RenderableInstance is { Count: > 0 } &&
                resource.RenderableInstance.All(entry => entry.Model != null && entry.Material != null && entry.Material.Shader != null),
            _ => false,
        };
        if (!resolved) throw new InvalidDataException($"Unresolved staged Taylor resource: {resource.resource_type}");
    }
    Console.WriteLine($"Verified Taylor spawn node and {stagedDisplay.functions.Count} display bindings in {target.Name}");
}

static uint ModelRecordCount(string path)
{
    using var file = File.OpenRead(path);
    Span<byte> header = stackalloc byte[8];
    file.ReadExactly(header);
    if (!header[..4].SequenceEqual("XMDB"u8))
        throw new InvalidDataException($"Unexpected model table header in {path}");
    return BinaryPrimitives.ReadUInt32LittleEndian(header[4..]);
}

static void RestoreNativeInstanceRanges(string original, string staged, bool addedPlacement)
{
    const int FirstInstance = 27 * 4, LastInstance = 28 * 4;
    byte[] before = File.ReadAllBytes(original), after = File.ReadAllBytes(staged);
    uint root = Read(before, 0);
    var originals = Headers(before);
    var outputs = Headers(after);
    foreach (var (id, offset) in originals)
    {
        int target = outputs[id];
        Write(after, target + FirstInstance, Read(before, offset + FirstInstance));
        uint end = Read(before, offset + LastInstance);
        Write(after, target + LastInstance, addedPlacement && id == root ? end + 1 : end);
    }
    File.WriteAllBytes(staged, after);

    static Dictionary<uint, int> Headers(byte[] data)
    {
        int table = checked((int)Read(data, 20) * 4);
        var headers = new Dictionary<uint, int>();
        for (int i = 0; i < Read(data, 24); i++)
        {
            int header = checked((int)Read(data, table + i * 4) * 4);
            headers.Add(Read(data, header + 16), header);
        }
        return headers;
    }

    static uint Read(byte[] data, int offset) => BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(offset));
    static void Write(byte[] data, int offset, uint value) => BinaryPrimitives.WriteUInt32LittleEndian(data.AsSpan(offset), value);
}

List<RenderableElements.Element> ImportRenderables(List<RenderableElements.Element> elements)
{
    var imported = new List<RenderableElements.Element>(elements.Count);
    foreach (var original in elements)
    {
        var model = source.Models.FindModel(original.Model) ?? throw new InvalidOperationException("Missing source renderable model");
        if (!models.TryGetValue(model, out var copy))
        {
            int before = target.Models.Entries.Count;
            copy = target.Models.ImportEntry(model);
            // Some CathodeLib builds append the source object despite returning the remapped copy.
            if (target.Models.Entries.Count > before && ReferenceEquals(target.Models.Entries[^1], model))
                target.Models.Entries[^1] = copy;
            models.Add(model, copy);
        }
        var element = new RenderableElements.Element
        {
            Model = copy.GetSubmesh(original.Model) ?? throw new InvalidOperationException("Missing imported submesh"),
            Material = target.Materials.ImportEntry(original.Material),
            ModelLocation = original.ModelLocation,
            MaterialLocation = original.MaterialLocation,
            ModelSubplatformDependent = original.ModelSubplatformDependent,
            MaterialSubplatformDependent = original.MaterialSubplatformDependent,
        };
        imported.Add(element);
        target.RenderableElements.Entries.Add(element);
    }
    for (int i = 0; i < imported.Count; i++)
        imported[i].LODs = ImportRenderables(elements[i].LODs);
    return imported;
}
