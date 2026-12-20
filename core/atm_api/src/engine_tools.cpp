#include "engine_impl.hpp"

namespace atm::api {
// Parameter schemas are JSON Schema (the MCP inputSchema); "project" is the .attome folder or a prj_ ID.

const Engine::Impl::Tool Engine::Impl::kTools[] = {
    {"project.create", "core", true, "Create a new .attome project folder with one empty Sequence.",
     R"({"type":"object","properties":{
       "path":{"type":"string","description":"Folder to create; \".attome\" is added when missing"},
       "name":{"type":"string"},
       "rate":{"type":"string","description":"Frame rate, e.g. \"30\", \"25\" or \"30000/1001\". Default 30"},
       "canvas":{"type":"object","properties":{"width":{"type":"integer"},"height":{"type":"integer"}},
                 "description":"Default 1920 x 1080"}},
       "required":["path"]})",
     &Impl::project_create},
    {"project.inspect", "core", false,
     "Summary of a project: sequences, tracks and (level \"tracks\") every clip with its ID, start and duration.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "level":{"type":"string","enum":["summary","tracks"],"description":"\"tracks\" also lists the clips"},
       "max_items":{"type":"integer","description":"Clips listed per track, default 200"}},
       "required":["project"]})",
     &Impl::project_inspect},
    {"project.get", "core", false, "One object (sequence, track, clip …) by Stable ID, with all its fields.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"id":{"type":"string"}},"required":["project","id"]})",
     &Impl::project_get},
    {"project.patch", "core", true,
     "Low-level edit with an ID-addressed Patch; prefer timeline.edit, and use this for what it does not cover. "
     "All ops apply or none do. guide.get shows the "
     "exact shapes of tracks, clips, text, dissolves, keyframes, effects and sound (topics: clips, text, dissolves, "
     "keyframes, effects, audio, times).\n"
     "Ops: add, remove, replace, move, insert_order, remove_order, test. A path is \"<StableID>/<field>[/…]\": add "
     "{\"op\":\"add\",\"path\":\"<track_id>/clips/$new:c1\",\"value\":{…}}, change {\"op\":\"replace\",\"path\":"
     "\"<clip_id>/timing/duration\",\"value\":\"3s\"}, delete {\"op\":\"remove\",\"path\":\"<clip_id>\"}. "
     "$new:<name> placeholders become Stable IDs (returned in id_map) and later ops of the same patch may use them. "
     "A refused patch says which rule failed and how to fix it. dry_run checks without changing anything.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "patch":{"type":"object","properties":{
         "ops":{"type":"array","items":{"type":"object","properties":{
           "op":{"type":"string","enum":["add","remove","replace","move","insert_order","remove_order","test"]},
           "path":{"type":"string"},"value":{},"to":{"type":"string"}},"required":["op","path"]}},
         "label":{"type":"string","description":"Short description shown in the history"},
         "base_revision":{"type":"integer","description":"Refuse the patch when the project moved past this revision"}},
         "required":["ops"]},
       "dry_run":{"type":"boolean"},
       "task_id":{"type":"string","description":"Groups several edits into one task"}},
       "required":["project","patch"]})",
     &Impl::project_patch},
    {"timeline.edit", "core", true,
     "Edit the timeline with high-level ops, all applied together as one undoable step: add_track, add_clip, add_text, "
     "add_adjustment, add_transition, delete, ripple_delete, move, trim, split, slip, roll, slide, add_effect, "
     "remove_effect, set_effect_enabled, link, unlink, set_property. A video with sound becomes linked picture and "
     "sound clips that edits keep together. "
     "Clip defaults are "
     "worked out for you (append to the track, the rest of the file, a Titles track for text, an Effects track under "
     "it for blur). Give an op \"id\": \"$new:name\" and later ops can use that name. guide.get topic \"timeline\" "
     "has every op's fields and a complete example. Times accept \"2.5s\", \"75@30\" or timecode.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "ops":{"type":"array","items":{"type":"object","properties":{
         "op":{"type":"string","enum":["add_track","add_clip","add_text","add_captions","sync_captions","add_adjustment","add_transition","delete",
                                       "ripple_delete","move","trim","split","duplicate","slip","roll","slide","set_speed","freeze_frame","set_reverse","detach_audio","fade","set_keyframe","remove_keyframe","fit_clip","delete_track","add_marker","remove_marker","add_effect","remove_effect",
                                       "set_effect_enabled","link","unlink","set_property"]},
         "id":{"type":"string","description":"$new:name for what this op creates"}},"required":["op"]}},
       "sequence":{"type":"string"},"label":{"type":"string"},"dry_run":{"type":"boolean"},
       "task_id":{"type":"string","description":"Groups several calls into one task"}},
       "required":["project","ops"]})",
     &Impl::timeline_edit},
    {"media.import", "core", true,
     "Add media files to the project as assets (probed for size, length and sound). Returns their asset IDs for "
     "timeline.edit add_clip. Importing a path again returns the same asset.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "paths":{"type":"array","items":{"type":"string"},"description":"Absolute paths of video, image or sound files"},
       "task_id":{"type":"string"}},
       "required":["project","paths"]})",
     &Impl::media_import},
    {"fonts.list", "core", false,
     "The font families a text clip can use (content.font, or font on add_text): the ones installed on this computer, or the bundled ones. A name not in "
     "the list falls back to the default font.",
     R"({"type":"object","properties":{}})", &Impl::fonts_list},
    {"library.add", "library", false,
     "Keep clips in the user's clip library, which every project can use: the clips (and their linked sound or picture) become one item, "
     "with copies of their files. Clips linked to the ones named come along unless linked is false (only the clips named: the music without its picture). "
     "part sound or picture keeps only that part of a video with its sound inside it. Returns the item's id.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clips":{"type":"array","items":{"type":"string"}},"name":{"type":"string"},"linked":{"type":"boolean","description":"Default true: the linked picture or sound comes too"},
       "part":{"type":"string","enum":["both","sound","picture"],"description":"For a video with its sound inside it: keep only its sound, or only its picture"}},"required":["project","clips"]})",
     &Impl::library_add},
    {"library.list", "library", false, "The items of the user's clip library, the newest first.", R"({"type":"object","properties":{}})", &Impl::library_list},
    {"library.add_character", "library", false,
     "Keep an entry of the project's cast in the user's library, with copies of its pictures and voice, so any other project can use it. "
     "library.insert on the item then adds a copy of it to that project's cast (under another name when the cast already has the name).",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "character":{"type":"string","description":"The entry's name or chr_ ID"},"name":{"type":"string"}},"required":["project","character"]})",
     &Impl::library_add_character},
    {"library.add_item", "library", false,
     "Keep something configured in the project in the user's library, for every project: kind effect (source: the fx_ ID of an effect of a clip, "
     "kept with its settings), workflow (source: a cwf_ Clip Workflow of the project, or a generative clip whose own workflow is kept) or "
     "text_style (source: a title or caption clip, kept as its looks without its words). library.insert then uses it: an effect or a text style "
     "needs `clip` (the clip that gets it), a workflow becomes a Clip Workflow of that project.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "kind":{"type":"string","enum":["effect","workflow","text_style"]},"source":{"type":"string"},"name":{"type":"string"}},"required":["project","kind","source"]})",
     &Impl::library_add_item},
    {"library.get", "library", false,
     "One library item with its clips: each {clip, audio, offset}. To put it in a project, pass them as snapshots to timeline.edit's duplicate "
     "op ({\"snapshot\": clip, \"track\", \"at\": start + offset}).",
     R"({"type":"object","properties":{"id":{"type":"string"}},"required":["id"]})", &Impl::library_get},
    {"library.insert", "library", true,
     "Put a library item into a project: its clips go in with their files, the first at `at` (default the end of the film), the others where the "
     "item had them, each on a track that is free there (a new one when none is). One edit: Undo takes the item out again.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "id":{"type":"string","description":"The library item, as library.list names it"},"at":{"type":"string","description":"A time like 2.5s, 75@30 or timecode"},
       "track":{"type":"string","description":"A track to try first for the clips of its kind"},"sequence":{"type":"string"},
       "clip":{"type":"string","description":"For an item of kind effect or text_style: the clip it goes on"}},"required":["project","id"]})",
     &Impl::library_insert},
    {"library.rename", "library", false, "Give a library item another name.",
     R"({"type":"object","properties":{"id":{"type":"string"},"name":{"type":"string"}},"required":["id","name"]})", &Impl::library_rename},
    {"library.remove", "library", false, "Take an item out of the clip library (its copies of the files go with it; projects that used it keep their clips).",
     R"({"type":"object","properties":{"id":{"type":"string"}},"required":["id"]})", &Impl::library_remove},
    {"skill.list", "skill", false,
     "START HERE for a kind of video you have not made before (a Short, ...): the skills available, built in and the project's own, each "
     "with what it is for. Read one with skill.get; it says which Tools to call in which order and what to ask the user.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID: adds the project's own skills"}}})",
     &Impl::skill_list},
    {"skill.get", "skill", false,
     "Read a skill: its instructions (body) and the files that come with it. With file: the text of one file (a recipe script).",
     R"({"type":"object","properties":{"id":{"type":"string"},"file":{"type":"string","description":"A path from the skill's files, e.g. scripts/sync_captions_to_voice.ps1"},
       "project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID: its own skills are found first"}},"required":["id"]})",
     &Impl::skill_get},
    {"skill.save", "skill", true,
     "Keep a skill in the project (name it with title, say when it is for in description, write the steps in body, markdown). With id of one the project "
     "has: change the fields given. One undoable edit. A project skill with the id of a built-in skill replaces it for this project.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "id":{"type":"string"},"title":{"type":"string"},"description":{"type":"string"},"body":{"type":"string"}},"required":["project"]})",
     &Impl::skill_save},
    {"skill.add_image", "skill", true,
     "Add a picture to a skill the project keeps (a niche): a look, a place, a frame to match. It is copied into the project; skill.get lists the "
     "pictures as full paths, so an agent can look at them (see.*) or give them to a model as references. label says what it shows.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "id":{"type":"string","description":"A skill of the project, as skl_ and its ID"},"path":{"type":"string","description":"A PNG, JPEG, WebP or BMP file"},"label":{"type":"string"}},"required":["project","id","path"]})",
     &Impl::skill_add_image},
    {"skill.remove_image", "skill", true, "Take a picture out of a skill the project keeps: its path as skill.get gives it, or its number from 1.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "id":{"type":"string"},"image":{"description":"The picture's path, or its number from 1"}},"required":["project","id","image"]})",
     &Impl::skill_remove_image},
    {"skill.delete", "skill", true, "Remove a skill the project keeps (built-in skills stay).",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"id":{"type":"string"}},"required":["project","id"]})",
     &Impl::skill_delete},
    {"guide.get", "core", false,
     "How to write the project: the shapes of tracks and clips, text, dissolves, keyframe animation, effects, sound "
     "and times, with examples ready to adapt. Read it before the first project.patch.",
     R"({"type":"object","properties":{"topic":{"type":"string","enum":["timeline","clips","text","dissolves","keyframes","effects","audio","times"],
       "description":"Leave out to get every topic"}}})",
     &Impl::guide_get},
    {"project.undo", "core", true, "Undo the last edit (steps: N). whole_task: also the edits before it made in the same task (an agent's turn in the editor is one task).",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"steps":{"type":"integer"},"whole_task":{"type":"boolean"}},"required":["project"]})",
     &Impl::project_undo},
    {"project.redo", "project", true, "Redo along the most recent branch of the undo tree. whole_task: the whole task at once.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"steps":{"type":"integer"},"whole_task":{"type":"boolean"}},"required":["project"]})",
     &Impl::project_redo},
    {"agent.status", "agent", false,
     "Whether the editor's Agent panel can answer: the agent program it starts (Claude Code, or the program in ATTOME_AGENT) and where it is.",
     R"({"type":"object","properties":{}})", &Impl::agent_status},
    {"agent.send", "agent", true,
     "The editor's Agent panel: one message to the agent program about a project, answered as a job (jobs.cancel stops it). The "
     "agent gets only Attome's Tools; every edit it makes in the turn is one task, so project.undo {whole_task: true} takes the turn "
     "back. context: short lines the editor adds (the workspace, the selection). The conversation is kept in the project folder "
     "(.attome/agent); conversation names one (default: the latest), new: true starts another. Read the answer with agent.read.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "message":{"type":"string"},"context":{"type":"array","items":{"type":"string"}},"conversation":{"type":"string"},
       "new":{"type":"boolean"}},"required":["project","message"]})",
     &Impl::agent_send},
    {"agent.read", "agent", false,
     "A conversation of the Agent panel: its events from index `after` on (user, text, tool, result, done), whether a turn is "
     "running, and the project's conversations.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "conversation":{"type":"string"},"after":{"type":"integer"}},"required":["project"]})",
     &Impl::agent_read},
    {"project.validate", "core", false, "Check the whole project against the semantic rules.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"}},"required":["project"]})", &Impl::project_validate},
    {"project.save", "project", true, "Write project.json now.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"}},"required":["project"]})", &Impl::project_save},
    {"project.close", "project", true, "Save and close a project.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"}},"required":["project"]})", &Impl::project_close},
    {"history.list", "project", false, "Edits (ChangeSets) of the current epoch and the HEAD.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"limit":{"type":"integer"}},"required":["project"]})",
     &Impl::history_list},
    {"time.parse", "project", false, "Convert any accepted time spelling to its canonical forms.",
     R"({"type":"object","properties":{"value":{"type":["string","object"],"description":"\"12.5s\", \"375@30\" (frames@rate), SMPTE \"00:00:12:15\" or {num,den} seconds"},"rate":{"type":"string"}},"required":["value"]})",
     &Impl::time_parse},
    {"edl.export", "edl", true,
     "Write a track's clips as a CMX 3600 cut list, which other editors read: one cut event for each clip made from a file, with its reel (from the "
     "file's name), source range, record range and clip name; a clip with a speed gets an M2 line. Timecode is non-drop-frame, or drop-frame for 29.97 and "
     "59.94; the film starts at `start` (01:00:00:00). tracks (names or IDs) default to the lowest picture track with clips; an audio track is written as AA "
     "events. Text, adjustment layers and generated clips are left out (named in left_out), and transitions are not written.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "output":{"type":"string","description":"The .edl file to write"},"tracks":{"type":"array","items":{"type":"string"}},"title":{"type":"string"},
       "start":{"type":"string","description":"Timecode of the first frame of the film, default 01:00:00:00"},"drop":{"type":"boolean"},"sequence":{"type":"string"}},
       "required":["project","output"]})",
     &Impl::edl_export},
    {"edl.import", "edl", true,
     "Read a CMX 3600 cut list into the project: each event becomes a clip of its file at its record time, with its source range and speed, all in one edit "
     "(Undo takes them out). The file of an event is found by its clip name (the `* FROM CLIP NAME:` line) or reel in `media` {name: file}, in the "
     "project's imported media, or in media_dir. If any file is missing nothing is changed and the answer names them. A list that starts at start "
     "(01:00:00:00) starts the film at zero. Sound-only events for a file that has a picture are left out and counted (its sound comes with it).",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "path":{"type":"string","description":"The .edl file"},"media":{"type":"object","additionalProperties":{"type":"string"}},"media_dir":{"type":"string"},
       "start":{"type":"string"},"source_start":{"type":"string","description":"Timecode of the first frame of the files, default 00:00:00:00"},
       "drop":{"type":"boolean"},"fps":{"type":"integer"},"sequence":{"type":"string"}},"required":["project","path"]})",
     &Impl::edl_import},
    {"subtitles.export", "subtitles", true,
     "Write the text clips of a track as a subtitle file (SRT or WebVTT, by the extension or format): one cue for each clip, from its start to its end. "
     "Without track it takes the one named Subtitles, else Captions. offset (seconds) shifts every cue.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "output":{"type":"string","description":"The .srt or .vtt file to write"},"format":{"type":"string","enum":["srt","vtt"]},
       "track":{"type":"string","description":"A track's name or ID"},"offset":{"type":"number"},"sequence":{"type":"string"}},"required":["project","output"]})",
     &Impl::subtitles_export},
    {"subtitles.import", "subtitles", true,
     "Read an SRT or WebVTT file into the project: each cue becomes a text clip (white with a dark outline, at the bottom) on a track named "
     "Subtitles (or `track`), in one edit that Undo takes out. A cue that runs into the next is cut short; the answer counts them. offset (seconds) "
     "shifts every cue; placement, size and color change the look (timeline.edit's add_text values).",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "path":{"type":"string","description":"The .srt or .vtt file"},"format":{"type":"string","enum":["srt","vtt"]},"track":{"type":"string"},
       "offset":{"type":"number"},"placement":{"type":"string","enum":["center","lower_third","top","bottom"]},"size":{"type":"number"},
       "color":{"type":"string"},"sequence":{"type":"string"}},"required":["project","path"]})",
     &Impl::subtitles_import},
    {"script.plan", "script", false,
     "Check and time the script of a Short before anything is made; no project is touched. Give scenes: [{say (the narration), label?, seconds?, "
     "start?, prompt? (the picture prompt, with {character} and {style})}], key_words?, character?, style?, target_words? [lo, hi]. Returns each scene "
     "with its start, end, word count, narration pace and the time the voice starts (voice_at, for voice.make), the cuts, the Variables the prompts "
     "need, and warnings (a line too fast or too slow for its scene, no closing . ! ?, a key word that is never said, a length outside target_seconds).",
     R"({"type":"object","properties":{"scenes":{"type":"array","items":{"type":"object","properties":{"say":{"type":"string"},"label":{"type":"string"},
       "seconds":{"type":"number"},"start":{"type":"number"},"prompt":{"type":"string"}},"required":["say"]}},
       "key_words":{"type":"array","items":{"type":"string"}},"character":{"type":"string"},"style":{"type":"string"},
       "target_words":{"type":"array","items":{"type":"integer"}},"target_seconds":{"type":"array","items":{"type":"number"}},"hook_max_seconds":{"type":"number"},"words_per_second":{"type":"number"},"voice_lead":{"type":"number"},"tail":{"type":"number"}},
       "required":["scenes"]})",
     &Impl::script_plan},
    {"script.scenes", "script", true,
     "Make the picture clips of a planned script: the Variables its prompts use ({character}, {style}: those the plan has a value for) become project Variables, then one "
     "generative clip for each scene with a prompt, from the scene's start and as long as the scene, named by its label, made with `model` (gen.models) or a project's "
     "`workflow`. transitions {types, seconds} adds a transition on each cut, the types in turn. Nothing is generated yet: run gen.run.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "plan":{"type":"object","description":"The answer of script.plan"},"model":{"type":"string"},"workflow":{"type":"string"},
       "transitions":{"type":"object","properties":{"types":{"type":"array","items":{"type":"string"}},"seconds":{"type":"number"}}},"sequence":{"type":"string"}},
       "required":["project","plan"]})",
     &Impl::script_scenes},
    {"script.apply", "script", true,
     "Put the on-screen text of a planned script on the timeline in one edit (Undo takes it out): a caption clip for each scene (one word at a time, key words in "
     "colour; timed from the scene's voice_clip when it has one), a label at each scene's start, an opening title (hook) and a closing line (cta). Pass plan "
     "(the answer of script.plan) and look: data for how it is drawn, all optional (captions {style, size, y, color, emphasis_color}, labels {size, y, color, "
     "seconds, extra}, hook {text, seconds, size, y, color, extra}, cta {text, at, seconds, size, y, color, extra}; extra takes what add_text takes: font, shadow, "
     "outline, background). dry_run returns the ops without changing the project.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "plan":{"type":"object","description":"The answer of script.plan"},"look":{"type":"object"},"dry_run":{"type":"boolean"},"sequence":{"type":"string"}},
       "required":["project","plan"]})",
     &Impl::script_apply},
    {"voice.make", "voice", true,
     "Make the voice clips of a script: one clip for each line {text, at}, starting at `at` (seconds, or a time like 3.1s) on the first audio track "
     "that is free there, made with `model` (a speech model from gen.models) and, when given, `voice` and `speed`. Nothing is spoken yet: "
     "run gen.run, then call voice.fit.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "model":{"type":"string"},"lines":{"type":"array","items":{"type":"object","properties":{"text":{"type":"string"},
       "at":{"description":"Seconds, or a time like 3.1s","type":["number","string"]},"voice":{"type":"string"}},"required":["text","at"]}},
       "voice":{"type":"string"},"speed":{"type":"number"},"sequence":{"type":"string"}},"required":["project","model","lines"]})",
     &Impl::voice_make},
    {"voice.fit", "voice", true,
     "After the voices are spoken: fit each to the time it has (up to the next voice, less `gap`) by its speed, push voices that overlap the one "
     "before, and set each one's gain so its loudest sample reaches target_peak. A voice whose speed changed has to be spoken again: the answer "
     "lists it in `rerun`; run gen.run and call this again. Safe to call any number of times: it changes nothing once the voices fit.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clips":{"type":"array","items":{"type":"string"},"description":"Default: every voice clip"},
       "speed_min":{"type":"number","description":"Default 1.0"},"speed_max":{"type":"number","description":"Default 1.4"},
       "gap":{"type":"number","description":"Seconds between voices, default 0.1"},"last_budget":{"type":"number","description":"Seconds for the last voice, default 3.75"},
       "budgets":{"type":"array","items":{"type":"number"},"description":"Seconds each voice may take, in order; default: up to the next voice"},
       "target_peak":{"type":"number","description":"0..1, default 0.9"}},"required":["project"]})",
     &Impl::voice_fit},
    {"asr.transcribe", "core", false,
     "Hear what a clip says, word by word, as a background job (jobs.get follows it, jobs.cancel stops it). Give project and clip (the part of the "
     "file it plays) or a path (a sound or video file, optionally from and duration in seconds). The result is {words: [{text, start, end}], "
     "language, model, cached}, times in seconds from the clip's start (or `from`). Runs on this computer with a speech model that models.fetch "
     "downloads once (whisper.small, or the more exact whisper.large-v3-turbo-q5: a third of the mistakes in Arabic); the better one installed is used. "
     "language auto finds the language, or give a code (en, ar). With project the transcript is kept in the project, in the file's own time: asked "
     "again for a clip of that file (trimmed, split, at another speed) it is answered at once, cached true; again true listens anew. For captions: "
     "add_captions {clip, words: <result.words>} (guide.get topic \"timeline\").",
     R"({"type":"object","properties":{"project":{"type":"string","description":"With clip: path of the .attome project folder, or its prj_ ID"},
       "clip":{"type":"string","description":"A clip made from a sound or video file"},
       "path":{"type":"string","description":"A sound or video file, instead of a clip"},
       "from":{"type":"number","description":"With path: seconds into the file, default 0"},
       "duration":{"type":"number","description":"With path: seconds to listen to, default to the end"},
       "language":{"type":"string","description":"auto (default), or a code such as en, ar, fr"},
       "again":{"type":"boolean","description":"Listen anew even when the project already has what the file says"},
       "model":{"type":"string","enum":["best","small","turbo"],"description":"best (default): the more exact one that is installed; small or turbo to choose"},
       "device":{"type":"string","enum":["auto","gpu","cpu"],"description":"auto (default): the graphics card, unless a generation is using it; the result says which ran"}}})",
     &Impl::asr_transcribe},
    {"audio.analyze", "core", false,
     "Where the beat is and how loud a sound is: bpm, the beat grid (first_beat and beats, in seconds of the file), confidence (3 and more is "
     "clear; has_beat says whether there is one), peak and RMS in dB, and the integrated loudness in LUFS (-23 for EBU R128 broadcast, about -14 for streaming). Pass path (the first two minutes, or from..to in seconds) or project "
     "and clip (the part the clip plays). Use it to cut to the beat, to set a clip's speed to a song, and to check a mix's levels.",
     R"({"type":"object","properties":{"path":{"type":"string","description":"A sound or video file"},
       "project":{"type":"string","description":"With clip: path of the .attome project folder, or its prj_ ID"},"clip":{"type":"string"},
       "from":{"type":"number","description":"Seconds"},"to":{"type":"number","description":"Seconds"},
       "min_bpm":{"type":"number","description":"Default 80"},"max_bpm":{"type":"number","description":"Default 180"}}})",
     &Impl::audio_analyze},
    {"video.extract_audio", "core", true,
     "The sound of a video (or sound) file, as its own WAV: a niche often fits one piece of music or one voice, not just its pace, so this "
     "keeps the actual sound to reuse. With project and no output it is imported as the project's own asset (asset_id, ready for "
     "timeline.edit add_clip); with output it is written there instead. At most 10 minutes; from..to (seconds) take a part of it.",
     R"({"type":"object","properties":{"path":{"type":"string","description":"A video or sound file"},
       "project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID; imports the sound as an asset"},
       "output":{"type":"string","description":"A .wav path to write instead of importing"},
       "from":{"type":"number","description":"Seconds"},"to":{"type":"number","description":"Seconds"}},"required":["path"]})",
     &Impl::video_extract_audio},
    {"comfyui.status", "gen", false,
     "ComfyUI, the program that runs the generating models: is Attome's own copy installed (installed, path), is it running, does the ComfyUI the engine talks "
     "to answer (running, address) and has it the nodes the engine uses (nodes: core_missing, and for each node pack ready and missing). Also what "
     "comfyui.install would fetch (download, packs with their licence and source). The models are separate: models.list.",
     R"({"type":"object","properties":{}})", &Impl::comfyui_status},
    {"comfyui.install", "gen", false,
     "Put ComfyUI on this computer with everything the engine uses, in one go, as a job (jobs.get): Comfy-Org's own portable release (2 GB, one pinned version, "
     "checked against the release's SHA-256), unpacked into Attome's tools folder; the node packs the engine's graphs use, each at one pinned commit "
     "(ComfyUI-KJNodes: low memory; the MiniMax H3 latent upscaler; Attome's Kokoro node: speech) with what they need of Python; "
     "it is pointed at Attome's models folder, started on 127.0.0.1, and its nodes are checked. A pack that fails is reported and the rest still works. "
     "ASK THE USER FIRST and show comfyui.status: 2 GB, and ComfyUI and KJNodes are GPL-3.0 programs of their own (Attome does not contain them). "
     "Windows with an NVIDIA card. Run again to add what is missing; what is already there is kept.",
     R"({"type":"object","properties":{"folder":{"type":"string","description":"Where to put it (absolute); default Attome's tools folder. A short path is safer: ComfyUI has deep folders."},
       "port":{"type":"integer","description":"Default 8188; the next free one when another ComfyUI already answers there"},
       "packs":{"type":"array","items":{"type":"string"},"description":"Default all three. An empty list: ComfyUI alone, enough for video and music."}}})",
     &Impl::comfyui_install},
    {"comfyui.start", "gen", false,
     "Start Attome's own ComfyUI (installed by comfyui.install) and wait until it answers; the engine then talks to it. It listens on 127.0.0.1 only and keeps "
     "running until comfyui.stop. Returns {running, address, nodes}. What it prints is in attome_comfyui.log beside it.",
     R"({"type":"object","properties":{"port":{"type":"integer"},"wait":{"type":"number","description":"Seconds to wait for it to answer, default 300"}}})",
     &Impl::comfyui_start},
    {"web.status", "web", false,
     "Whether web motion graphics can be drawn here: the Chromium browser found (Edge or Chrome; ATTOME_BROWSER names another). Nothing is downloaded. "
     "Read the skill web-motion before using web.preview and web.render.",
     R"({"type":"object","properties":{}})", &Impl::web_status},
    {"web.preview", "web", false,
     "Draw one frame of a web page (HTML, CSS, JavaScript) at `at` seconds into a PNG, to look at before rendering. The page's clock, its CSS animations "
     "and Web Animations are set to that time. page_errors lists what the page threw.",
     R"({"type":"object","properties":{"html":{"type":"string","description":"The page, whole"},"path":{"type":"string","description":"Or an .html file, or a folder with index.html"},
       "at":{"type":"number","description":"Seconds into the animation, default 0"},"output":{"type":"string","description":"The .png to write"},
       "width":{"type":"integer"},"height":{"type":"integer"},"transparent":{"type":"boolean"},"network":{"type":"boolean","description":"Let the page fetch from the internet; default false"},
       "timeout":{"type":"number"}},"required":["output"]})",
     &Impl::web_preview},
    {"web.render", "web", false,
     "Render a web page's animation frame by frame: a job (jobs.get shows the frames). output: a folder for a PNG sequence that keeps transparency "
     "(frame_000000.png ..., with sequence.json; the default for a folder is transparent), or an .mp4 (opaque). Every frame is exact: the page's clock, "
     "requestAnimationFrame, CSS animations and Web Animations are set to the frame's time, whatever the page's speed. Put the result on the timeline "
     "with timeline.edit add_clip {path: <the folder or the .mp4>, track: \"new\"}: a sequence keeps its transparency over the video below.",
     R"({"type":"object","properties":{"html":{"type":"string"},"path":{"type":"string"},"output":{"type":"string","description":"A folder, or an .mp4"},
       "seconds":{"type":"number"},"frames":{"type":"integer"},"fps":{"type":"number","description":"Default 24; match the sequence"},
       "width":{"type":"integer"},"height":{"type":"integer"},"transparent":{"type":"boolean"},"network":{"type":"boolean"},"timeout":{"type":"number"},
       "workers":{"type":"integer","description":"Pages that draw at once (default: one a second of animation, up to 6). 1 for a page that carries anything from one frame to the next"}},"required":["output"]})",
     &Impl::web_render},
    {"blender.status", "blender", false,
     "Is a Blender on this computer, which one and its version, and what blender.install would fetch (a file, its size, its licence). Attome runs "
     "Blender headless to draw 3D scenes, titles and motion graphics for the film; a Blender that is already installed is used as it is. "
     "Read the skill blender before using it.",
     R"({"type":"object","properties":{"quick":{"type":"boolean","description":"Do not ask the program its version, for an interface that must not wait"}}})", &Impl::blender_status},
    {"blender.install", "blender", false,
     "Fetch Blender (the Blender Foundation's own portable release, 5.2.2, checked against its published SHA-256) when the computer has none: a job "
     "(jobs.get shows the bytes). ASK THE USER FIRST and show blender.status: about 400 MB, and Blender is a GPL-3.0 program of its own that Attome "
     "only runs. It is not needed when blender.status says installed.",
     R"({"type":"object","properties":{"folder":{"type":"string","description":"Where to put it (absolute); default Attome's tools folder"}}})",
     &Impl::blender_install},
    {"blender.run", "blender", false,
     "Run Python in a headless Blender and get back what it printed and `result`. The scene lives in a .blend file: pass blend to open one, save (true = "
     "back into blend, or a path) to keep the changes; with no blend it starts from an empty scene. `bpy` and the helper module `ab` (camera, lights, "
     "materials, 3D text, models, spins and orbits) are ready; the skill blender lists them. A script that fails returns the Python traceback. "
     "To draw the scene use blender.render; to read a file use blender.inspect.",
     R"({"type":"object","properties":{"code":{"type":"string","description":"Python for Blender"},"script":{"type":"string","description":"The path of a .py file, instead of code"},
       "blend":{"type":"string","description":"A .blend file to open first"},"save":{"description":"true: write the changes back into blend; a path: save a new .blend there"},
       "empty":{"type":"boolean","description":"Start from an empty scene; the default when no blend is given"},"timeout":{"type":"number","description":"Seconds allowed, default 300"}}})",
     &Impl::blender_run},
    {"blender.inspect", "blender", false,
     "What a .blend file holds: its objects with place, size and materials, lights, the camera, the render settings and the frame range.",
     R"({"type":"object","properties":{"blend":{"type":"string"}},"required":["blend"]})", &Impl::blender_inspect},
    {"blender.render", "blender", false,
     "Draw a scene with Blender: a job (jobs.get shows the frames). Give blend, or code that builds the scene (as blender.run), and output: a .png or "
     ".jpg file draws one frame, a .mp4 file draws the frame range as a video, a folder draws a PNG sequence (frame_0001.png ...). transparent keeps the "
     "background clear in PNGs, to lay the result over the film. quality draft draws at half size with few samples: use it to look, then draw final. "
     "The result is a file: add it to the film with timeline.edit add_clip.",
     R"({"type":"object","properties":{"blend":{"type":"string"},"code":{"type":"string","description":"Python that builds the scene first"},
       "output":{"type":"string","description":"An absolute path: .png, .jpg, .mp4, or a folder"},"engine":{"type":"string","enum":["eevee","cycles","workbench"]},
       "quality":{"type":"string","enum":["draft","final"]},"width":{"type":"integer"},"height":{"type":"integer"},"fps":{"type":"integer"},
       "samples":{"type":"integer"},"transparent":{"type":"boolean"},"frame":{"type":"integer","description":"The frame of a single picture"},
       "start":{"type":"integer"},"end":{"type":"integer"},"gpu":{"type":"boolean","description":"Cycles on the graphics card, true by default"},
       "timeout":{"type":"number","description":"Seconds allowed, default 3600"}},"required":["output"]})",
     &Impl::blender_render},
    {"comfyui.stop", "gen", false, "Stop the ComfyUI that Attome started. A ComfyUI the user started is left alone.",
     R"({"type":"object","properties":{}})", &Impl::comfyui_stop},
    {"ytdlp.status", "core", false,
     "Whether the optional video downloader (yt-dlp, open source, Unlicense) is on this computer: found, path, tools_dir, and what ytdlp.install would fetch. "
     "It is needed only to save a video from a link (video.fetch).",
     R"({"type":"object","properties":{}})", &Impl::ytdlp_status},
    {"ytdlp.install", "core", false,
     "Fetch the video downloader (yt-dlp, about 18 MB) once from its own GitHub release into Attome's tools folder, checked against the release's checksum list. "
     "Ask the user first: it is optional, and what a link may be used for is theirs to check. A job (jobs.get).",
     R"({"type":"object","properties":{}})", &Impl::ytdlp_install},
    {"video.fetch", "core", false,
     "Save the video of a web link (at most 720 p, one video, no playlist) to a folder as a job; the result has path and title. Needs ytdlp.install first. "
     "Meant for studying a style (video.analyze, niche-from-video) of a video the user may use; it is not for copying or re-uploading someone else's work.",
     R"({"type":"object","properties":{"url":{"type":"string","description":"https:// link of one video"},"folder":{"type":"string","description":"Where to save it; default Attome's downloads folder"},"cookies_file":{"type":"string","description":"A cookies.txt exported from the browser, when its own sign-in file cannot be read. Ask the user first."},"cookies_from_browser":{"type":"string","enum":["chrome","edge","firefox","brave","opera","vivaldi"],"description":"For a site that asks for a sign-in (YouTube: not a bot): use the sign-in of this browser. Ask the user first."}},"required":["url"]})",
     &Impl::video_fetch},
    {"video.analyze", "core", false,
     "The numbers of a finished video's style: shot cuts (cut_times, in seconds of the file) and their rhythm (cuts per second, average, shortest and longest shot), "
     "brightness and contrast (0 to 1), the five main colours with their share, and its sound (loudness LUFS, peak, bpm and what share of the cuts fall on the beat). "
     "Reads at most 180 s (from..to in seconds). The words come from asr.transcribe; the look and the tone are read from see.contact_sheet. The niche-from-video skill "
     "turns all of it into a draft niche.",
     R"({"type":"object","properties":{"path":{"type":"string","description":"A video file"},
       "from":{"type":"number","description":"Seconds"},"to":{"type":"number","description":"Seconds"}},"required":["path"]})",
     &Impl::video_analyze},
    {"music.fit", "core", true,
     "Fit a music clip to the film: find its tempo and beat (audio.analyze), set its speed so the tempo becomes bpm (within half and double), cut its start to the "
     "first beat at or after `from` (seconds of the file), put that beat at `at` (seconds of the film; default where the clip is now), and with `until` end the clip "
     "there. One edit; Undo takes it back. Fails with E_NO_BEAT when the music has no clear beat.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"clip":{"type":"string"},
       "bpm":{"type":"number"},"at":{"type":"number"},"until":{"type":"number"},"from":{"type":"number"}},"required":["project","clip"]})",
     &Impl::music_fit},
    {"clip.motion", "core", true,
     "Put the same movement on clips: `keys` is [{property (scale | position | rotation | opacity), at (seconds from the clip's start) | at_end (seconds before its end), value "
     "(a number, or [x, y] for scale and position), relative (the value changes the clip's own: a factor for scale and opacity, an offset for position and rotation), ease "
     "(ease_out_expo, ease_out_back, ease_in_out_quad ...), hold}]. A punch-in at a cut is scale 1.2 relative at 0 with ease_out_expo, then 1.0 at 0.33; a shake is a run "
     "of small position offsets. A key where the clip has one takes the new value. One edit; Undo takes it back. Keep the keys in a look file and pass them again to repeat it.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"clips":{"type":"array","items":{"type":"string"}},
       "keys":{"type":"array","items":{"type":"object","properties":{"property":{"type":"string","enum":["scale","position","rotation","opacity"]},"at":{"type":"number"},"at_end":{"type":"number"},
       "value":{},"relative":{"type":"boolean"},"ease":{"type":"string"},"hold":{"type":"boolean"}},"required":["property","value"]}}},"required":["project","clips","keys"]})",
     &Impl::clip_motion},
    {"text.pop", "core", true,
     "Sound words that burst out at a moment (POOF!, BOING!): `words` is [{at (seconds), say, color?, y?}]. Each is a bold text clip of `seconds` (default 0.87) with a dark "
     "shadow under it, on the tracks Pop words and Pop shadow, and bounces in from small, wobbles, settles and fades out. `keys` replaces that pop with your own clip.motion "
     "keys; `shadow` {color, offset} changes the shadow. Two edits (the words, then their motion); Undo twice takes them back.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "words":{"type":"array","items":{"type":"object","properties":{"at":{"type":"number"},"say":{"type":"string"},"color":{"type":"string"},"y":{"type":"number"}},"required":["at","say"]}},
       "seconds":{"type":"number"},"size":{"type":"number"},"keys":{"type":"array"},"shadow":{"type":"object"}},"required":["project","words"]})",
     &Impl::text_pop},
    {"render.devices", "core", false,
     "Where rendering runs: every GPU here (name, driver, discrete or integrated, memory, whether it can render and why not), the choice (auto, cpu, or a "
     "GPU's name) and in_use: the device that renders now and why. Automatic takes the discrete GPU; an integrated one only when a timing check shows it "
     "beats the CPU; and the CPU while a generation is running (the GPU is left to it). check: true measures every GPU again (a 1080p blur on the GPU "
     "and on the CPU). Today the GPU makes the effects (blur, sharpen, grade, vignette, grain, LUT) of clips and adjustment layers; keys and the "
     "drawing of the layers are still made on the CPU. jobs.get of an export says rendered_on.",
     R"({"type":"object","properties":{"check":{"type":"boolean"},"refresh":{"type":"boolean","description":"false: the GPUs listed before, without asking Vulkan again"}}})", &Impl::render_devices},
    {"render.set_device", "core", true,
     "Choose where rendering runs: \"auto\" (the default), \"cpu\", or a GPU by its name or index from render.devices. Remembered in the user's settings. "
     "Returns what render.devices returns.",
     R"({"type":"object","properties":{"device":{"type":["string","integer"]}},"required":["device"]})", &Impl::render_set_device},
    {"media.codecs", "core", false,
     "The formats this machine can write: mp4 (H.264, the operating system's encoder), wav, jpeg, png_sequence, and prores and dnxhr, which are written by an FFmpeg program of your own "
     "(Attome ships none: it looks on the PATH, in ATTOME_FFMPEG and at the saved ffmpeg_path). With ffmpeg_path that program is remembered (\"\" forgets it). The answer says which "
     "FFmpeg was found, its version and its license (lgpl, gpl or nonfree: only the build's own; Attome uses its prores_ks and dnxhd encoders and no GPL library) and the formats it allows. "
     "Then render.sequence format prores (profile proxy | lt | standard | hq | 4444 | 4444xq) or dnxhr (profile lb | sq | hq | hqx | 444).",
     R"({"type":"object","properties":{"ffmpeg_path":{"type":"string"}}})", &Impl::media_codecs},
    {"flash.cuts", "core", true,
     "Flash on every cut: an adjustment layer (default 0.23 s) at the start of each clip of `track` but the first (or at each clip of `clips`), whose brightness starts at "
     "`brightness` (default 0.65) and falls to nothing, shaped by `ease`. Adjustment layers on the Effects track: remove one with delete. One edit; Undo takes them all back.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"track":{"type":"string"},
       "clips":{"type":"array","items":{"type":"string"}},"seconds":{"type":"number"},"brightness":{"type":"number"},"saturation":{"type":"number"},"ease":{"type":"string"}},"required":["project"]})",
     &Impl::flash_cuts},
    {"sequence.create", "core", true,
     "Add another sequence (an empty timeline) to the project: a cut for another platform or ratio, a reel of a film. `canvas` {width, height} and `rate` default to the first "
     "sequence's. Returns its ID: pass it as `sequence` to the Tools that edit or read a sequence (a Tool given a clip works in that clip's sequence by itself). One edit; Undo takes it back.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"name":{"type":"string"},
       "canvas":{"type":"object","properties":{"width":{"type":"integer"},"height":{"type":"integer"}}},"rate":{"type":"string"}},"required":["project"]})",
     &Impl::sequence_create},
    {"music.cuts", "core", true,
     "Cut a clip on the beats of a music clip: every `every`-th beat (default 1) that falls inside the clip (and inside from..until, seconds of the film). Beats are found with "
     "audio.analyze and placed where the music plays (its speed and start), so it works after music.fit. Linked sound is cut with the picture. One edit; Undo takes it back. "
     "Fails with E_NO_BEAT when the music has no clear beat or none falls inside the clip.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"music":{"type":"string"},"clip":{"type":"string"},
       "every":{"type":"integer"},"from":{"type":"number"},"until":{"type":"number"}},"required":["project","music","clip"]})",
     &Impl::music_cuts},
    {"audio.duck", "core", true,
     "Lower a music clip's level under other clips (the voice) and bring it back after them: `over` lists clip IDs, or a track ID for all its clips; `db` is how far "
     "it goes down (default 12), `ramp` the seconds it takes each way (default 0.12). Writes audio.keyframes.duck_db on the music clip (replacing its ducking keys), added "
     "to its level, which stays its own (gain_db, or its gain_db keys); timeline.edit remove_keyframe {property duck_db} takes the ducking away. One edit; Undo takes it back.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"clip":{"type":"string"},
       "over":{"type":"array","items":{"type":"string"}},"db":{"type":"number"},"ramp":{"type":"number"}},"required":["project","clip","over"]})",
     &Impl::audio_duck},
    {"audio.match", "core", true,
     "Bring clips to one loudness: each clip named (clips: [...], or track: all of its clips) gets the gain (audio.gain_db) that takes its own sound to "
     "`lufs` (default -17, right for speech in a film; a shot of only the place's air: about -30). Generated takes come out at different levels: run this on "
     "the spoken clips of a film before the music goes under them. Clips without sound are skipped. One edit; Undo takes it back. A clip is "
     "raised only as far as its loudest instant allows (a shout, a hammer hit in a voice take keeps it quiet), unless limit is true: then it gets "
     "the whole gain and a limiter (audio.limit_db -1) holds those peaks under -1 dB; limited_db says by how much.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clips":{"type":"array","items":{"type":"string"}},"track":{"type":"string","description":"Instead of clips: every clip of this track"},
       "lufs":{"type":"number","description":"Default -17"},"limit":{"type":"boolean","description":"Default false: reach lufs and limit the peaks"}},"required":["project"]})",
     &Impl::audio_match},
    {"music.make", "core", true,
     "Make a piece of music from words (ACE-Step 1.5, run by the user's ComfyUI; about 10 s for a minute of music once loaded). tags: the genre, the "
     "instruments and the mood (\"gentle warm piano, soft strings, wonder, slow\"); bpm and key (\"C major\", \"E minor\") set tempo and colour; lyrics default "
     "to [instrumental]. Writes a 48 kHz stereo WAV: pass output (a file), or project to keep it in the project and import it (asset_id comes back for "
     "timeline.edit add_clip). A piece stays at one level from start to end: for a scene that changes, make one piece for each part and cut between them. "
     "Put it under speech with audio.duck. seed gives another piece for the same words.",
     R"({"type":"object","properties":{"tags":{"type":"string","description":"Genre, instruments, mood"},
       "seconds":{"type":"number","description":"5 to 240, default 30"},"bpm":{"type":"integer","description":"40 to 220, default 100"},
       "key":{"type":"string","description":"Such as C major or E minor; default C major"},
       "lyrics":{"type":"string","description":"Default [instrumental]"},"language":{"type":"string","description":"Of the lyrics, a code; default en"},
       "seed":{"type":"integer"},"output":{"type":"string","description":"The .wav to write"},
       "project":{"type":"string","description":"Instead of output: path of the .attome project folder, or its prj_ ID"}},
       "required":["tags"]})",
     &Impl::music_make},
    {"sfx.make", "core", true,
     "Make a sound effect: whoosh (builds and lands on a cut), click, pop, riser (builds up to its end; seconds sets the length), impact. "
     "Writes a 48 kHz stereo WAV: pass output (a file), or project to put it in the project and import it (asset_id comes back for "
     "timeline.edit add_clip). seed makes the noise differ.",
     R"({"type":"object","properties":{"kind":{"type":"string","enum":["whoosh","click","pop","riser","impact"]},"output":{"type":"string"},
       "project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},"seed":{"type":"integer"},"seconds":{"type":"number"}},
       "required":["kind"]})",
     &Impl::sfx_make},
    {"sfx.from_video", "core", true,
     "The sound effects of what happens in a video: HunyuanVideo-Foley (in the user's ComfyUI) watches it and makes the sounds of its actions "
     "in sync, as long as the video (at most 30 s). Give path, or project and clip (a generated shot: its Take's whole file). prompt: the sounds, "
     "bigger than life (\"a hammer smashes an egg shell, exaggerated impact\"); negative: what to leave out (default: voices, speech, music, noise). "
     "Use it on shots where nobody speaks or moves their mouth: with people talking it invents mumbling that sounds like a second voice. Check "
     "each result with asr.transcribe (words = voices: another seed, or keep the shot's own sound). Writes a 48 kHz stereo WAV to output, or "
     "imports it with project (asset_id); place it where the clip's file starts. size xxl or xl; offload for a smaller card.",
     R"({"type":"object","properties":{"path":{"type":"string"},"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clip":{"type":"string"},"prompt":{"type":"string"},"negative":{"type":"string"},"seed":{"type":"integer"},
       "steps":{"type":"integer","description":"10 to 100, default 50"},"guidance":{"type":"number","description":"Default 4.5"},
       "size":{"type":"string","enum":["xxl","xl"]},"offload":{"type":"boolean"},"output":{"type":"string","description":"The .wav to write"}}})",
     &Impl::sfx_from_video},
    {"gen.image", "core", true,
     "Make a still picture from words with the user's ComfyUI (seconds): cast portraits, places, first frames for gen.create_clip. model: "
     "krea2.turbo-int8 (default when here; non-commercial) or z-image.turbo-int8 (Apache 2.0). prompt: four or five plain sentences (who, where, "
     "light, lens). realism: the realism add-on, 0 = off (Krea 2: 1-2; Z-Image: about 1). style_images (Krea 2): one to three pictures whose look "
     "it takes, not their faces. width, height: multiples of 16, 256-2048, default 1024. Writes output (.png), or with project imports it "
     "(asset_id). seed: another picture for the same words. start_image: a picture to start from, such as shot.render's colour guide; strength: "
     "how much is drawn again. From a guide the layout holds only at Krea 2 0.6-0.7 (default 0.65) or Z-Image 0.75-0.85 (default 0.8); higher "
     "ignores it. Without width and height: about 1 MP in its shape.",
     R"({"type":"object","properties":{"prompt":{"type":"string"},"model":{"type":"string","enum":["krea2.turbo-int8","z-image.turbo-int8"]},
       "width":{"type":"integer"},"height":{"type":"integer"},"seed":{"type":"integer"},"steps":{"type":"integer","description":"1 to 50, default 8"},
       "realism":{"type":"number","description":"0 (off) to 2.5"},"style_images":{"type":"array","items":{"type":"string"}},
       "style_strength":{"type":"number","description":"0 to 2, default 1"},
       "start_image":{"type":"string","description":"A picture to start from: image to image"},
       "strength":{"type":"number","description":"With start_image: 0.05 keeps it, 1 draws anew; default 0.65 for Krea 2, 0.8 for Z-Image"},
       "strength_map":{"type":"string","description":"With start_image, instead of strength: a grey picture, each pixel its own strength, white is 1"},"output":{"type":"string","description":"The .png to write"},
       "project":{"type":"string","description":"Instead of output: path of the .attome project folder, or its prj_ ID"}},"required":["prompt"]})",
     &Impl::gen_image},
    {"media.remove", "core", true,
     "Take a file out of the project: every clip made from it (and the clips linked to them) is deleted, then the asset itself. "
     "Pass asset (its ast_ ID) or the file's path. A clip on a locked track stops it. Undo takes two steps: the clips, then the asset.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "asset":{"type":"string"},"path":{"type":"string"}},"required":["project"]})",
     &Impl::media_remove},
    {"media.probe", "core", false,
     "Size, frame rate, duration and audio format of a media file. Still pictures (PNG, JPEG, BMP, GIF, TGA) report "
     "image: true and their size, and have no duration.",
     R"({"type":"object","properties":{"path":{"type":"string","description":"Absolute path of the file"}},
       "required":["path"]})",
     &Impl::media_probe},
    {"see.frames", "core", false,
     "Render frames of the sequence as JPEG pictures, to check an edit by eye. Times past the end show the last "
     "frame. The files are replaced by the next see.* call.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "times":{"type":"array","items":{"type":["string","object"],"description":"\"12.5s\", \"375@30\" (frames@rate), SMPTE \"00:00:12:15\" or {num,den} seconds"},"minItems":1,"maxItems":16},
       "height":{"type":"integer","description":"Picture height in pixels, default 540"},
       "sequence":{"type":"string","description":"Sequence ID, default the first"}},
       "required":["project","times"]})",
     &Impl::see_frames},
    {"see.contact_sheet", "core", false,
     "One JPEG with evenly spaced frames of the whole sequence in a grid, each labelled with its timecode. The "
     "quickest way to review a cut before rendering it.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "count":{"type":"integer","description":"Number of frames, 1 to 48, default 12"},
       "columns":{"type":"integer","description":"Default 4"},
       "tile_height":{"type":"integer","description":"Pixels per frame, default 180"},
       "sequence":{"type":"string"}},
       "required":["project"]})",
     &Impl::see_contact_sheet},
    {"render.sequence", "core", false,
     "Export a sequence to an H.264 + AAC .mp4 as a background job (with format prores or dnxhr a .mov made by your own FFmpeg, see media.codecs, `profile` picks the flavour: ProRes proxy | lt | standard | hq | 4444 | 4444xq, DNxHR lb | sq | hq | hqx | 444; with format wav its sound only, with jpeg one frame as a picture, with png_sequence a numbered PNG for each frame in the folder `output`: lossless 8-bit pictures for a colour or effects pipeline, to be paired with a wav of the sound); from and to export only a part; rate makes it at another frame rate (24, 25, 30, 50, 60, \"30000/1001\": the sources play at their own times). Returns job_id at once; follow it with jobs.get. `not_made` lists the generative clips of the part that are not made yet (nothing of their own is drawn) or out of date (their last Take is drawn): gen.run makes them.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "output":{"type":"string","description":"Absolute path of the .mp4 to write; for png_sequence the folder"},
       "height":{"type":"integer","description":"Output height, default the canvas height"},
       "bitrate":{"type":"integer"},"audio":{"type":"boolean"},
       "profile":{"type":"string","description":"For prores and dnxhr: the profile, default hq"},
       "format":{"type":"string","enum":["mp4","prores","dnxhr","wav","jpeg","png_sequence"],"description":"mp4 video (the default), prores or dnxhr a .mov through your own FFmpeg (media.codecs says if there is one), wav the sound only, jpeg one frame: the one at from, png_sequence a PNG for each frame in the folder output name_000000.png, numbered by frame"},
       "from":{"type":"string","description":"Where the export starts, such as 2.5s or 00:00:02:15; default the start"},
       "to":{"type":"string","description":"Where the export ends, the frame there not included; default the end"},
       "overwrite":{"type":"boolean","description":"Default true"},"sequence":{"type":"string"}},
       "required":["project","output"]})",
     &Impl::render_sequence},
    {"gen.status", "gen", false,
     "The generative clips of a project, in the order they would run: each one's state (clean, dirty with the reason, empty, locked), "
     "its Takes, and whether it can run on this computer: a clip is not ready while a node of its "
     "workflow has no model chosen (G_MODEL_UNSET), a model this version does not know (G_MODEL_UNKNOWN) or one that is not "
     "installed (G_MODEL_MISSING, with the model's title and the bytes still to download: start it with models.fetch).",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"}},"required":["project"]})", &Impl::gen_status},
    {"gen.run", "gen", true,
     "Generate clips as a background job (units are steps; follow it with jobs.get, stop it with jobs.cancel). scope: \"dirty\" "
     "(default: every clip whose Take is not what its inputs ask for, or that has none), \"all\", \"selected\" (clips: [...], plus what "
     "they need upstream that is itself dirty) or \"selected_and_after\" (and every clip that starts from them). Clips run in "
     "dependency order; a step whose result is in the cache is not run again; a locked clip never runs. new_take: true makes "
     "another Take of the named clips with the next seed. dry_run: true returns the plan only: for every clip its state (clean, "
     "dirty, empty, locked), the reason, whether it runs, and the number of steps. A finished clip gets a Take and selects it.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "scope":{"type":"string","enum":["dirty","all","selected","selected_and_after"]},
       "clips":{"type":"array","items":{"type":"string"}},"new_take":{"type":"boolean"},"dry_run":{"type":"boolean"}},
       "required":["project"]})",
     &Impl::gen_run},
    {"gen.engines", "gen", false,
     "The engines that can run models here (the user's ComfyUI when its address is set), each with whether it answers, its version and device.",
     "", &Impl::gen_engines},
    {"gen.set_comfyui", "gen", false,
     "Set the address of the user's own ComfyUI (for example http://127.0.0.1:8188), used as an engine; \"\" stops using it. "
     "The address is remembered. Returns whether ComfyUI answers there, its version and device.",
     R"({"type":"object","properties":{"address":{"type":"string"}},"required":["address"]})", &Impl::gen_set_comfyui},
    {"gen.models", "gen", false,
     "The models a generative clip can be made with: each with its title, whether its files are installed, whether an engine here "
     "runs it, the optional inputs it accepts and the clip lengths it makes.",
     "", &Impl::gen_models},
    {"gen.nodes", "gen", false,
     "What a Clip Workflow is built from: the node kinds with their input and output ports (name, type, required), and every "
     "model with the kinds it runs, its settings (type, range, options, default), the optional inputs it accepts, whether "
     "its files are installed and whether an engine here runs each kind.",
     "", &Impl::gen_nodes},
    {"gen.create_clip", "gen", true,
     "Add a generative clip: a prompt and a model (or a workflow of the project's library). It goes at the end of the picture track (or at: a time), gets its own copy "
     "of the built-in Shot workflow for that model (its Instance: change it and no other clip changes), and is not generated yet: run gen.run. start_from: \"previous\" (or a clip ID) makes "
     "it start on the last frame of that clip, with a Clip Reference and a Get Frame node. The size is the canvas's shape at about 0.9 megapixels on the model's grid (a Project node), the length is the clip's Duration (a Clip node).",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "prompt":{"type":"string"},"model":{"type":"string","description":"An id from gen.models"},
       "workflow":{"type":"string","description":"Instead of a model: the ID of a Clip Workflow of the project's library, a key of its workflows"},"seconds":{"type":"number"},
       "seed":{"type":"integer"},"name":{"type":"string"},
       "megapixels":{"type":"number","description":"The size it is made at, in the canvas's shape: 0.9 by default. 0.45 is a DRAFT: the same shot, less sharp, about three times faster. Work at draft size until what happens in the shots is right (skill film)."},
       "start_from":{"type":"string","description":"\"previous\" or a generative clip's ID"},"at":{"type":"string"},
       "start_image":{"type":"string","description":"Instead of start_from: a picture file the clip starts on, such as a first frame made with gen.image"},
       "start_at":{"type":"number","description":"With start_from: start on that clip's frame at this many seconds, not on its last frame"},
       "start_crop":{"type":"array","items":{"type":"number"},"description":"With start_from: [x, y, w, h], fractions of that frame: start on this part of it, enlarged. A CLOSE-UP THAT STARTS INSIDE A WIDER SHOT of the same scene keeps its room, light and where people are (skill film). Give the part the shape of the canvas (w equal to h as fractions)."},
       "continue_from":{"type":"string","description":"\"previous\" or a generative clip's ID (MiniMax H3): carry on from that clip seamlessly. The last 22 frames and the sound under them lead into this clip; it starts where that one ends and skips its first 22 frames, so playback is one take. At most 14.08 s."},
       "settings":{"type":"object","description":"Settings of the model, by name (gen.nodes lists them): for MiniMax H3 stage (preview | final: the latent upscaler and a refine pass), final_megapixels, sparse_keep_percent (0 = off), low_memory (on | off), steps, sampler, attention."},
       "voice":{"type":"string","description":"The path of a sound file (MiniMax H3): the speaker takes its timbre; cite it in the prompt as <Audio 1> (gen.dialogue_prompt writes that)."},
       "characters":{"type":"array","items":{"type":"string"},"description":"Names or IDs of entries of the project's cast (character.list) the shot shows: each becomes a Character node in the clip's workflow, its pictures feed the model's references and one of them gives the voice. Changing an entry later marks the clip to be made again. gen.dialogue_prompt returns this list for the subjects that name a character."},
       "voices":{"type":"array","items":{"type":"string"},"description":"With characters: the ones whose voice samples the speakers take (default: every one that has a sample). gen.dialogue_prompt returns this list."},
       "references":{"type":"array","items":{"type":"string"},"description":"Paths of picture files the model must reproduce as they are (for a model that lists references in its inputs: MiniMax H3 Singularity), cited in the prompt as <Image 1>, <Image 2> in this order (gen.dialogue_prompt writes that for subjects with image: true). Use it for a product, a face or a place that has to look like the picture."},
       "keyframes":{"type":"array","items":{"type":"object"},"description":"[{path, at}]: pictures inside the clip, each shown to the model at its seconds (for a model that lists keyframes in its inputs: MiniMax H3)."},
       "track":{"type":"string"},"sequence":{"type":"string"},
       "with_audio":{"type":"boolean","description":"Default false: a video model's own guessed ambience (not every model has one) is left out of the mix, the same as with_audio on add_clip. true keeps it. The default is true for a scene with spoken lines of its own (a <d>...</d> tag in the prompt, or a voice): the model's sound is then the dialogue."}},"required":["project","prompt"]})",
     &Impl::gen_create_clip},
    {"gen.dialogue_prompt", "gen", false,
     "Write the structured prompt MiniMax H3 reads for scenes with people who speak, from a plain description: subjects "
     "(<Subject N>, each with an optional voice), shots with their camera, action and lines {subject, text, tone, language}, the look, "
     "the setting, the soundscape and the music. Returns {prompt}, to give to gen.create_clip. Nothing is generated.",
     R"({"type":"object","properties":{
       "project":{"type":"string","description":"Needed only when a subject names a character of the project's cast"},
       "style":{"type":"string","description":"The look of the whole scene, e.g. \"2d anime style, clean linework, soft cel shading\""},
       "setting":{"type":"string","description":"The place and the light"},
       "subjects":{"type":"array","items":{"oneOf":[{"type":"string"},{"type":"object","properties":{"description":{"type":"string"},"character":{"type":"string","description":"An entry of the project's cast, by name or ID (needs project): its description (written as {Name}, so the prompt follows later changes to it), its pictures (cited as <Image N>) and its voice sample (<Audio N>, one for each speaker) are used; the answer then lists characters and voices for gen.create_clip"},"attributes":{"type":"array","items":{"type":"string"},"description":"With character: attributes of the entry this shot should show, by name"},"voice":{"type":"boolean","description":"true: this subject takes the timbre of the clip's voice sound, cited as <Audio N>"},"image":{"type":"boolean","description":"true: a picture of this subject is given as a reference image (gen.create_clip references, in the order of the subjects that say true), cited as <Image N>"}},"required":["description"]}]}},
       "shots":{"type":"array","items":{"type":"object","properties":{"camera":{"type":"string"},"action":{"type":"string"},
         "lines":{"type":"array","items":{"type":"object","properties":{"subject":{"type":"integer","description":"1 = <Subject 1>"},"text":{"type":"string"},"tone":{"type":"string"},"language":{"type":"string"}},"required":["subject","text"]}}}}},
       "continuous":{"type":"boolean","description":"Default true: one shot from beginning to end, no cuts"},
       "soundscape":{"type":"string"},"music":{"type":"string"}},"required":["shots"]})",
     &Impl::gen_dialogue_prompt},
    {"character.list", "cast", false,
     "The project's cast: the people, places and things that must look and sound the same in every clip that shows them. Each entry has a kind "
     "(character, location or prop), a name, a description (how it looks: words for the picture prompt), a personality (how it speaks and behaves: for "
     "whoever writes its lines), reference pictures, a voice sample and free attributes. START HERE before writing scenes for a film: use the cast "
     "that is there, and add who is missing with character.create.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "kind":{"type":"string","enum":["character","location","prop"]}},"required":["project"]})",
     &Impl::character_list},
    {"character.get", "cast", false, "One entry of the cast, by its name or its ID.",
     R"({"type":"object","properties":{"project":{"type":"string"},"character":{"type":"string","description":"Its name or its chr_ ID"}},"required":["project","character"]})",
     &Impl::character_get},
    {"character.create", "cast", true,
     "Add an entry to the cast. Its pictures and its voice sample are copied into the project's cast folder. Use it in a shot with gen.create_clip "
     "characters: [name], and in a prompt with gen.dialogue_prompt subjects: [{character: name}]; on the canvas it is a Character node. A reference "
     "picture can be a frame of a take you like (take the frame with ffmpeg or video.analyze, then pass the file).",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "name":{"type":"string"},"kind":{"type":"string","enum":["character","location","prop"],"description":"Default character"},
       "description":{"type":"string","description":"How it looks, as words for the picture prompt"},
       "personality":{"type":"string","description":"How it speaks and behaves; not used for the picture"},
       "references":{"type":"array","items":{"oneOf":[{"type":"string"},{"type":"object","properties":{"path":{"type":"string"},"label":{"type":"string"}},"required":["path"]}]},"description":"Pictures the model must reproduce: a path, or {path, label, crop: [x, y, w, h] (fractions of the picture), at: seconds (the frame of a video file)}. FOR A PERSON GIVE A TIGHT CROP OF THE FACE with almost no background: the model copies whatever else is in a reference (its wall, its framing) into the film. A frame of a take you like works: path the take's video, at the second, crop the face"},
       "voice":{"type":"string","description":"A sound file: a few seconds of this voice alone"},
       "attributes":{"type":"object","description":"Anything else worth keeping, by name: text, number or yes/no, such as alive: false or age: 34"},
       "model":{"oneOf":[{"type":"string"},{"type":"object","properties":{"path":{"type":"string"},"scale":{"type":"number","exclusiveMinimum":0},"up":{"type":"string","enum":["y","z"]}},"required":["path"]}],"description":"Its 3D model: a glTF 2.0 file (.glb, or a .gltf that holds all its data), copied into the project. scale makes one unit of the file a metre, 1 by default; up is the file's up axis, y by default as glTF writes it"},
       "stand_in":{"type":"object","description":"For an entry without a 3D model: the simple shape that stands for it in the scenes and the guides a shot is made from (a real model, when given, is drawn instead). Every field may be left out. A character: a figure (height_m, build, hair, top_length, colours: skin, hair, top, bottom, shoes). A prop: shape (box, cylinder, bench, chair, table, post, door, car, tree), size_m [width, height, depth], colour, lamp (a post with a lamp). A location: shape (ground, room, street), size_m, colours (ground, floor, walls, road, pavement). Leave it out for a prop or a location and the shape is guessed from the name and description, as from \"Bench\" or \"a wooden bench\"","properties":{"height_m":{"type":"number","minimum":0.4,"maximum":2.5,"description":"A character's height, default 1.7"},"build":{"type":"string","enum":["slim","medium","broad"]},"hair":{"type":"string","enum":["none","short","shoulder","long"]},"top_length":{"type":"string","enum":["hip","knee"],"description":"knee: a coat or a dress to the knees"},"colours":{"type":"object","description":"Each \"#rrggbb\", as the picture should show them: a character's skin, hair, top, bottom, shoes; a location's ground, floor, walls, road, pavement"},"shape":{"type":"string","enum":["box","cylinder","bench","chair","table","post","door","car","tree","ground","room","street"]},"size_m":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"[width, height, depth] in metres"},"colour":{"type":"string","description":"A prop's colour, \"#rrggbb\""},"lamp":{"type":"boolean"}}}},
       "required":["project","name"]})",
     &Impl::character_create},
    {"character.update", "cast", true,
     "Change an entry of the cast. attributes are merged (null takes one away); references replaces the pictures, add_references adds to them, "
     "remove_references takes out by path, label or number (from 1); voice: null takes the voice away; model gives it a 3D model, "
     "model: {scale, up} alone changes how the one it has is placed, model: null takes it away. Every clip whose workflow reads the entry "
     "is then out of date and gen.run makes it again.",
     R"({"type":"object","properties":{"project":{"type":"string"},"character":{"type":"string","description":"Its name or its chr_ ID"},
       "name":{"type":"string"},"kind":{"type":"string","enum":["character","location","prop"]},"description":{"type":"string"},"personality":{"type":"string"},
       "references":{"type":"array","description":"As in character.create: paths or {path, label, crop, at}"},"add_references":{"type":"array","description":"As in character.create"},"remove_references":{"type":"array"},
       "voice":{"type":["string","null"]},"attributes":{"type":"object"},
       "model":{"description":"As in character.create; or {scale, up} to change those of the model it has; null takes the model away"},
       "stand_in":{"type":["object","null"],"description":"As in character.create; the fields given are changed (colours one by one; a new shape without size_m takes that shape's size), null takes it back to the defaults"}},"required":["project","character"]})",
     &Impl::character_update},
    {"character.delete", "cast", true, "Take an entry out of the cast. Refused while a clip's workflow reads it (a Character node). "
     "Its placements in the scenes go with it, and a scene it is the set of has no set then, all in one edit.",
     R"({"type":"object","properties":{"project":{"type":"string"},"character":{"type":"string","description":"Its name or its chr_ ID"}},"required":["project","character"]})",
     &Impl::character_delete},
    {"character.use", "cast", true,
     "Make a generative clip that is already there show an entry of the cast: a Character node is added to the clip's own workflow, its pictures "
     "feed the model's references and its voice sample the model's voice. The prompt is not changed: name the entry in it as {Name} (the answer "
     "gives prompt_name). For a new clip, gen.create_clip characters does this in one step.",
     R"({"type":"object","properties":{"project":{"type":"string"},"clip":{"type":"string","description":"A generative clip"},
       "character":{"type":"string","description":"Its name or its chr_ ID"},"voice":{"type":"boolean","description":"Default true: also give its voice sample"}},
       "required":["project","clip","character"]})",
     &Impl::character_use},
    {"character.unuse", "cast", true,
     "The reverse of character.use: take an entry of the cast out of a generative clip. Its Character node and links go from the clip's workflow, and the "
     "model's references and voice are exposed on the clip again when nothing else feeds them. The prompt is not changed: take {Name} out of it (the answer "
     "gives prompt_name). The entry may already be deleted from the cast: give its chr_ ID.",
     R"({"type":"object","properties":{"project":{"type":"string"},"clip":{"type":"string","description":"A generative clip"},
       "character":{"type":"string","description":"Its name or its chr_ ID"}},"required":["project","clip","character"]})",
     &Impl::character_unuse},
    {"scene.list", "world", false,
     "The project's scenes, in order: where the entries of the cast stand in 3D (placements: position in metres, y up, and turn in "
     "degrees around the up axis, 0 facing +z), the set (a location of the cast) and the shots, each a camera on the scene. Every "
     "shot of a scene shows the same blocking, which keeps cuts consistent.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"}},"required":["project"]})",
     &Impl::scene_list},
    {"scene.get", "world", false, "One scene, by its name or its scn_ ID: its set, placements, shots and lines (each with who says it and the listener).",
     R"({"type":"object","properties":{"project":{"type":"string"},"scene":{"type":"string","description":"Its name or its scn_ ID"}},"required":["project","scene"]})",
     &Impl::scene_get},
    {"scene.create", "world", true,
     "Add a scene: a place and who and what stands where in it. set is a location of the cast; place puts entries of the cast in it "
     "(one entry may be placed more than once: two chairs). An entry placed without a position stands in a row along x, 1 m apart. "
     "Then make its shots with shot.create.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "name":{"type":"string"},"set":{"type":"string","description":"A location of the cast, by name or ID"},
       "place":{"type":"array","items":{"oneOf":[{"type":"string"},{"type":"object","properties":{"entry":{"type":"string","description":"A cast entry, by name or ID"},
         "position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"x, y, z in metres; y is up, the ground is y 0"},
         "turn":{"type":"number","description":"Degrees around the up axis; 0 faces +z (towards the default camera), 90 faces +x"},
         "pose":{"type":"string","enum":["standing","walking","sitting","arms_crossed","hand_raised","hand_to_face","looking_down"],"description":"A person's pose: their stand-in figure takes it and the framing words of a shot say it (a real model is not posed, but the words still say it). Default standing"},
         "end":{"type":["object","null"],"description":"Where it is when the scene's action ends: it walks there (through via), turns, puts down or hands over (leave), then takes the pose","properties":{"position":{"type":"array","items":{"type":"number"}},"turn":{"type":"number"},"pose":{"type":"string","enum":["standing","walking","sitting","arms_crossed","hand_raised","hand_to_face","looking_down"]},
           "via":{"type":["array","null"],"maxItems":8,"items":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"description":"Points walked through in order, straight legs between them, as round a table"},
           "take":{"type":["string","null"],"description":"A thing placed in the scene (plc_ ID or name) picked up on the way, within 1 m of the path"},
           "leave":{"description":"What it does at the end with the thing it has: \"put\" (down, on the thing within 1 m or the ground), {\"give\": a person placed} (hands it over), null keeps it"}}},
         "holds":{"type":["string","null"],"description":"A thing placed in the scene (plc_ ID or name) in the right hand from the start; one thing at a time"}},"required":["entry"]}]}}},
       "required":["project","name"]})",
     &Impl::scene_create},
    {"scene.update", "world", true,
     "Change a scene in one edit: name, set (null takes it away), place adds placements as in scene.create, move changes them "
     "({placement: plc_ ID, position?, turn?, pose?, end?, holds?}), unplace takes them out (a plc_ ID, or a cast entry: all of its placements). "
     "end: where a person is when the scene's action ends (laid over the end it has; null: they do not move). The action is everyone "
     "going from start to end together: a walk (through end.via), a turn, a put or a give (end.leave), then the pose; things move with "
     "the hand that has them (holds, end.take). Each shot shows a part of it (shot.update span). Lines (what the "
     "people say, in order): add_line {who, text, tone?, language?, to?, after?} (who and to: a person placed, by plc_ ID or name; to "
     "defaults to the one the speaker faces), update_line {line, ...}, remove_line [IDs], move_line {line, index}; a shot says the "
     "ones it carries (shot.update lines). The answer lists added_lines.",
     R"({"type":"object","properties":{"project":{"type":"string"},"scene":{"type":"string","description":"Its name or its scn_ ID"},
       "name":{"type":"string"},"set":{"type":["string","null"]},
       "place":{"type":"array","description":"As in scene.create"},
       "move":{"type":"array","items":{"type":"object","properties":{"placement":{"type":"string"},"position":{"type":"array","items":{"type":"number"}},"turn":{"type":"number"},
         "pose":{"type":"string","enum":["standing","walking","sitting","arms_crossed","hand_raised","hand_to_face","looking_down"]},"end":{"type":["object","null"],"description":"Where it is when the scene's action ends: it walks there (through via), turns, puts down or hands over (leave), then takes the pose","properties":{"position":{"type":"array","items":{"type":"number"}},"turn":{"type":"number"},"pose":{"type":"string","enum":["standing","walking","sitting","arms_crossed","hand_raised","hand_to_face","looking_down"]},
           "via":{"type":["array","null"],"maxItems":8,"items":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"description":"Points walked through in order, straight legs between them, as round a table"},
           "take":{"type":["string","null"],"description":"A thing placed in the scene (plc_ ID or name) picked up on the way, within 1 m of the path"},
           "leave":{"description":"What it does at the end with the thing it has: \"put\" (down, on the thing within 1 m or the ground), {\"give\": a person placed} (hands it over), null keeps it"}}},
         "holds":{"type":["string","null"],"description":"A thing placed in the scene (plc_ ID or name) in the right hand from the start; one thing at a time"}},"required":["placement"]}},
       "unplace":{"type":"array","items":{"type":"string"}},
       "add_line":{"type":"array","items":{"type":"object","properties":{"who":{"type":"string"},"text":{"type":"string"},"tone":{"type":"string"},"language":{"type":"string"},"to":{"type":"string"},"after":{"type":"string","description":"A line's ID: add after it; default at the end"}},"required":["who","text"]}},
       "update_line":{"type":"array","items":{"type":"object","properties":{"line":{"type":"string"},"who":{"type":"string"},"text":{"type":"string"},"tone":{"type":["string","null"]},"language":{"type":["string","null"]},"to":{"type":["string","null"]}},"required":["line"]}},
       "remove_line":{"type":"array","items":{"type":"string"}},
       "move_line":{"type":"array","items":{"type":"object","properties":{"line":{"type":"string"},"index":{"type":"integer","minimum":0}},"required":["line","index"]}}},"required":["project","scene"]})",
     &Impl::scene_update},
    {"scene.delete", "world", true, "Take a scene out of the project, with its placements and its shots.",
     R"({"type":"object","properties":{"project":{"type":"string"},"scene":{"type":"string","description":"Its name or its scn_ ID"}},"required":["project","scene"]})",
     &Impl::scene_delete},
    {"shot.list", "world", false, "The shots of one scene, or of every scene, in order: each a name and a camera (position, target, lens_mm).",
     R"({"type":"object","properties":{"project":{"type":"string"},"scene":{"type":"string","description":"Its name or its scn_ ID; default every scene"}},"required":["project"]})",
     &Impl::shot_list},
    {"shot.get", "world", false, "One shot, by its sht_ ID, or by its name (with scene when several scenes have a shot of that name).",
     R"({"type":"object","properties":{"project":{"type":"string"},"shot":{"type":"string"},"scene":{"type":"string"}},"required":["project","shot"]})",
     &Impl::shot_get},
    {"shot.create", "world", true,
     "Add a shot to a scene: a camera on its blocking. camera: position and target in metres (y up) and lens_mm, the focal length on a "
     "full-frame camera (35 normal, 85 portrait, 18 wide). What is not given is the default: 1.6 m high, 6 m in front (+z), looking at "
     "1.2 m above the middle, 35 mm. Without a name it is Shot N. prompt: what happens in the shot (shot.generate uses it). sound: none (default: "
     "the video model's own sound muted, for a shot without lines), model (kept) or made (shot.sound makes it from the picture). camera_end: "
     "where a camera that moves in the shot ends (as camera, laid over it); the move is said in words and drawn in the guides.",
     R"({"type":"object","properties":{"project":{"type":"string"},"scene":{"type":"string","description":"Its name or its scn_ ID"},"name":{"type":"string"},"prompt":{"type":"string"},"sound":{"type":"string","enum":["none","model","made"]},
       "camera":{"type":"object","properties":{"position":{"type":"array","items":{"type":"number"}},"target":{"type":"array","items":{"type":"number"}},
         "lens_mm":{"type":"number","minimum":4,"maximum":1200}}},
       "camera_end":{"type":["object","null"],"properties":{"position":{"type":"array","items":{"type":"number"}},"target":{"type":"array","items":{"type":"number"}},
         "lens_mm":{"type":"number","minimum":4,"maximum":1200}}},"span":{"type":["array","null"],"items":{"type":"number","minimum":0,"maximum":1},"minItems":2,"maxItems":2,"description":"[from, to]: the part of the scene's action the shot shows; default all of it"},
       "lines":{"type":["array","null"],"items":{"type":"string"},"description":"IDs of the scene's lines this shot carries, from scene.get"},"follow":{"type":["object","null"],"properties":{"who":{"type":"array","items":{"type":"string"},"description":"The people it follows: plc_ IDs from scene.get, or cast names placed in the scene"},"how":{"type":"string","enum":["move","turn"],"description":"move (default): the camera goes along with them, keeping its place to them; turn: it stays where it stands and pans with them"}},"description":"A camera that follows people who walk (their ends, scene.update); null: none. A shot has follow or camera_end, not both: one given takes the other away"}},"required":["project","scene"]})",
     &Impl::shot_create},
    {"shot.update", "world", true,
     "Change a shot: name, prompt (what happens in it), camera (the parts given are laid over the camera it has), or sound (none, model or made; "
     "the clip made from the shot keeps its own sound for model and mutes it otherwise). camera_end: where a moving camera ends (laid over the "
     "end it has, or the start for a new one; null: a still camera); the path is straight, or an arc round the target when the target "
     "stays and so does the distance to it. span: [from, to], the part of the scene's action (its people's ends, scene.update) the shot "
     "shows; null: all of it. lines: the scene's lines it carries (IDs; null for none): its sound is then model unless set, and "
     "line_seconds the length they need. follow: a camera that goes with people who walk. shot.get answers move and action, in words.",
     R"({"type":"object","properties":{"project":{"type":"string"},"shot":{"type":"string"},"scene":{"type":"string"},"name":{"type":"string"},"prompt":{"type":"string"},"sound":{"type":"string","enum":["none","model","made"]},
       "camera":{"type":"object","properties":{"position":{"type":"array","items":{"type":"number"}},"target":{"type":"array","items":{"type":"number"}},
         "lens_mm":{"type":"number","minimum":4,"maximum":1200}}},
       "camera_end":{"type":["object","null"],"properties":{"position":{"type":"array","items":{"type":"number"}},"target":{"type":"array","items":{"type":"number"}},
         "lens_mm":{"type":"number","minimum":4,"maximum":1200}}},"span":{"type":["array","null"],"items":{"type":"number","minimum":0,"maximum":1},"minItems":2,"maxItems":2,"description":"[from, to]: the part of the scene's action the shot shows; default all of it"},
       "lines":{"type":["array","null"],"items":{"type":"string"},"description":"IDs of the scene's lines this shot carries, from scene.get; null for none"},"follow":{"type":["object","null"],"properties":{"who":{"type":"array","items":{"type":"string"},"description":"The people it follows: plc_ IDs from scene.get, or cast names placed in the scene"},"how":{"type":"string","enum":["move","turn"],"description":"move (default): the camera goes along with them, keeping its place to them; turn: it stays where it stands and pans with them"}},"description":"A camera that follows people who walk (their ends, scene.update); null: none. A shot has follow or camera_end, not both: one given takes the other away"}},"required":["project","shot"]})",
     &Impl::shot_update},
    {"shot.delete", "world", true, "Take a shot out of its scene.",
     R"({"type":"object","properties":{"project":{"type":"string"},"shot":{"type":"string"},"scene":{"type":"string"}},"required":["project","shot"]})",
     &Impl::shot_delete},
    {"shot.render", "world", false,
     "Draw a shot's guides from its camera, as the Shot workspace's Camera view shows it: colour.png (each model in its colours, a person "
     "without a model as a stand-in figure in the placement's pose, plain light, a grey ground), depth.png (near is light) and one mask per placement (white where it is seen), in <project>/.attome/guides/<shot>/, "
     "written over each time. The answer lists each placement with how much of the frame it covers and its box in the frame (0..1), so you can "
     "check who is in the shot and how big before generating. width and height: default the Sequence's frame. at: a point of the shot "
     "(start, end, or 0 to 1): its camera there and its people at that point of its span of the action; in guides/<shot>/end or at_<t*1000>. "
     "Floor lines a metre apart and shadows (floor_lines, shadows: default true) keep the room's depth in a first frame; areas.png "
     "(dark: people and things, grey: floor, walls, white: sky); warnings: nothing behind the people. A room's floor is drawn on to the camera.",
     R"({"type":"object","properties":{"project":{"type":"string"},"shot":{"type":"string"},"scene":{"type":"string"},"sequence":{"type":"string"},
         "at":{"type":["string","number"]},"floor_lines":{"type":"boolean"},"shadows":{"type":"boolean"},
         "width":{"type":"integer","minimum":64,"maximum":4096},"height":{"type":"integer","minimum":64,"maximum":4096}},"required":["project","shot"]})",
     &Impl::shot_render},
    {"shot.frame", "world", true,
     "Make a shot's first frame without its video, to look at it first: draws the guides (shot.render) and makes the picture from the colour "
     "guide with gen.image (the shot's prompt, each placed entry's description, where it is and which way it faces). Answers job_id, path "
     "and framing at once; when the job is done (jobs.get) the shot keeps the picture as frame {path, seed, layout}, and shot.generate "
     "starts from it while the shot is unchanged. A new file each time. prompt given: kept on the shot. seed, strength, image_model: as "
     "gen.image. Seconds, not minutes: make several and keep the one you like. The frame is checked against the guides (checks: the "
     "share still the guide's grey, how close its layout is); retries (default 1): one more with the next seed when a check fails, "
     "both kept. strength_map: a strength per area (off: it invents), strengths {things, floor, sky}.",
     R"({"type":"object","properties":{"project":{"type":"string"},"shot":{"type":"string"},"scene":{"type":"string"},"prompt":{"type":"string"},
         "image_model":{"type":"string","enum":["krea2.turbo-int8","z-image.turbo-int8"]},"strength":{"type":"number"},"seed":{"type":"integer"},
         "strength_map":{"type":"boolean"},"strengths":{"type":"object"},"retries":{"type":"integer","minimum":0,"maximum":3},"floor_lines":{"type":"boolean"},"shadows":{"type":"boolean"},"sequence":{"type":"string"}},"required":["project","shot"]})",
     &Impl::shot_frame},
    {"shot.sound", "world", true,
     "Make the sound of what happens in a shot's video (sfx.from_video: HunyuanVideo-Foley in ComfyUI, no voices; a job, about a minute "
     "for 5 s) and put it under the shot's clip on an audio track at the level of a place's air (-30 LUFS). It replaces the shot's earlier made "
     "sound on the timeline; the shot's sound becomes made. For shots where nobody speaks. prompt: the sounds (default: the shot's prompt).",
     R"({"type":"object","properties":{"project":{"type":"string"},"shot":{"type":"string"},"scene":{"type":"string"},"prompt":{"type":"string"},
         "seed":{"type":"integer"},"size":{"type":"string","enum":["xxl","xl"]},"sequence":{"type":"string"}},"required":["project","shot"]})",
     &Impl::shot_sound},
    {"shot.generate", "world", true,
     "Make a shot's video from its 3D. The first frame is the shot's own (shot.frame) while the shot is unchanged, else one is made "
     "as shot.frame makes it. Then the clip that starts on it, the "
     "placed cast in the frame as its characters. The first time it adds the clip (named as the shot) and links it to the shot; again, "
     "the same clip is made again: another Take, the earlier ones kept (new_clip: a new clip beside it). prompt: what happens (default: "
     "the shot's; given, kept on the shot). model: default H3 Singularity. new_frame: a new first frame. image_model, strength: as "
     "gen.image. The clip's sound follows the shot's sound. run (default true): gen.run. A shot that moves (camera_end; people with "
     "an end): the action and the move in words (move_words: after, or first), warnings for what looks rushed; end_frame (a trial, "
     "off): an end picture. Lines: H3's dialogue prompt from the 3D. seconds: default the lines' or the action's time (3-15 s), else 5.",
     R"({"type":"object","properties":{"project":{"type":"string"},"shot":{"type":"string"},"scene":{"type":"string"},"prompt":{"type":"string"},
         "model":{"type":"string"},"image_model":{"type":"string","enum":["krea2.turbo-int8","z-image.turbo-int8"]},"strength":{"type":"number"},
         "seconds":{"type":"number"},"megapixels":{"type":"number"},"seed":{"type":"integer"},"sequence":{"type":"string"},"settings":{"type":"object"},
         "keyframes":{"type":["string","array"],"description":"off (default), auto, or seconds into the shot: a picture of the moment someone walks behind a thing, made from the first frame with her moved there, given to the video model at that time (a trial: FILM_LAB 68, 69)."},"keyframe_strength":{"type":"number","description":"How much her place may change in the keyframe, 0.3-1 (default 0.65)."},"keyframe_lead":{"type":"boolean","description":"With auto: one more keyframe on the way there (default true)."},"strength_map":{"type":"boolean"},"strengths":{"type":"object"},"retries":{"type":"integer","minimum":0,"maximum":3},"floor_lines":{"type":"boolean"},"shadows":{"type":"boolean"},"new_frame":{"type":"boolean"},"new_clip":{"type":"boolean"},"run":{"type":"boolean"},"end_frame":{"type":"boolean"},"move_words":{"type":"string","enum":["after","first"]}},"required":["project","shot"]})",
     &Impl::shot_generate},
    {"scene.generate", "world", true,
     "Make every shot of a scene, in its order, as one job (jobs.get follows it all; jobs.cancel stops it). First frames that are "
     "missing or out of date are made (as shot.frame), then each shot's clip as shot.generate makes it, placed on the timeline right "
     "after the clip of the shot before (a clip already there stays), then one gen.run. One task: one project.undo whole_task takes it "
     "all back. Answers cuts: what may look wrong at each cut (line: the camera crosses the line between two people; jump: two cameras "
     "almost the same; missing: a person gone for one shot; repeat: two shots show the same moving part of the action; line_twice: two "
     "shots carry one line). split_action: each shot its equal part of the action, in order. split_lines: the lines shared over the "
     "shots, a new speaker in a new shot. check_only: only the shots and the cuts, nothing made. shots: only these "
     "(names or IDs). new_frames: new first frames for all. The other options: as shot.generate, for every shot.",
     R"({"type":"object","properties":{"project":{"type":"string"},"scene":{"type":"string"},"shots":{"type":"array","items":{"type":"string"}},
         "model":{"type":"string"},"seconds":{"type":"number"},"megapixels":{"type":"number"},"seed":{"type":"integer"},"sequence":{"type":"string"},
         "settings":{"type":"object"},"new_frames":{"type":"boolean"},"check_only":{"type":"boolean"},"end_frame":{"type":"boolean"},
         "split_action":{"type":"boolean"},"split_lines":{"type":"boolean"},"move_words":{"type":"string","enum":["after","first"]},
         "image_model":{"type":"string","enum":["krea2.turbo-int8","z-image.turbo-int8"]},"strength":{"type":"number"},"keyframes":{"type":["string","array"],"description":"off (default), auto, or seconds into the shot: a picture of the moment someone walks behind a thing, made from the first frame with her moved there, given to the video model at that time (a trial: FILM_LAB 68, 69)."},"keyframe_strength":{"type":"number","description":"How much her place may change in the keyframe, 0.3-1 (default 0.65)."},"keyframe_lead":{"type":"boolean","description":"With auto: one more keyframe on the way there (default true)."},"strength_map":{"type":"boolean"},"strengths":{"type":"object"},"retries":{"type":"integer","minimum":0,"maximum":3},"floor_lines":{"type":"boolean"},"shadows":{"type":"boolean"}},"required":["project","scene"]})",
     &Impl::scene_generate},
    {"gen.save_to_library", "gen", true,
     "Publish a generative clip's own workflow to the project's library as a new Clip Workflow (a card in the Generate panel). "
     "The clip keeps its own; its input values are not part of the copy. name: the library's name for it (default: the workflow's).",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clip":{"type":"string"},"name":{"type":"string"}},"required":["project","clip"]})",
     &Impl::gen_save_to_library},
    {"gen.reset_clip", "gen", true,
     "Put a generative clip's workflow back to the Clip Workflow it was copied from (its source): the built-in Shot, or the library "
     "workflow as it is now. One undoable edit; the clip's values for inputs the original does not have are dropped.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clip":{"type":"string"}},"required":["project","clip"]})",
     &Impl::gen_reset_clip},
    {"gen.save_preset", "gen", true,
     "Keep a generative clip's input values under a name as a Preset of the Clip Workflow it was made from (a Preset of the same name "
     "and source is replaced). The project's \"presets\" hold them.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clip":{"type":"string"},"name":{"type":"string"}},"required":["project","clip","name"]})",
     &Impl::gen_save_preset},
    {"gen.apply_preset", "gen", true,
     "Put a Preset's values on a generative clip, for the inputs its workflow has, in one undoable edit. Returns how many were set and "
     "which were skipped (inputs the clip's workflow lacks).",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clip":{"type":"string"},"preset":{"type":"string","description":"A pre_ ID"}},"required":["project","clip","preset"]})",
     &Impl::gen_apply_preset},
    {"gen.node_results", "gen", false,
     "What each node of a generative clip's workflow made last, for the nodes whose result is in the cache and is what the clip's inputs "
     "ask for now: {node ID: {key, files: {output port: file}}}. An editor shows the picture of a node from it.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clip":{"type":"string"}},"required":["project","clip"]})",
     &Impl::gen_node_results},
    {"gen.export_workflow", "gen", false,
     "Write a Clip Workflow to a file: a workflow of the project's library (workflow: cwf_ ID) or a clip's own (clip). The file is "
     "Attome's own format; gen.import_workflow reads it back, in this project or another, and the workflow runs the same.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "workflow":{"type":"string"},"clip":{"type":"string"},"path":{"type":"string"}},"required":["project","path"]})",
     &Impl::gen_export_workflow},
    {"gen.import_workflow", "gen", true,
     "Read a Clip Workflow from a file into the project's library: Attome's own export, or a ComfyUI workflow saved as API format. From "
     "ComfyUI, the nodes Attome has (CLIPTextEncode, KSampler, SamplerCustomAdvanced, VAEDecode) come with their links, text and seed; "
     "every other node is named in `unmatched`. name: what to call it.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "path":{"type":"string"},"name":{"type":"string"}},"required":["project","path"]})",
     &Impl::gen_import_workflow},
    {"gen.select_take", "gen", true,
     "Choose which Take of a generative clip plays. The clip's inputs go back to what made that Take; clips that start from it become dirty.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clip":{"type":"string"},"take":{"type":"string"}},"required":["project","clip","take"]})",
     &Impl::gen_select_take},
    {"gen.check_take", "gen", false,
     "Check the selected Take of a generative clip, as the skill film asks after every gen.run: is there a cut inside the shot (cut.score above cut_limit; "
     "a cut to a copy of a reference picture measures 0.3 to 1), is what is said the script (the lines of the clip's prompt, or `lines`; heard by the speech "
     "model: match under 0.9, or added words), is someone still speaking when the clip ends (end_db above -34), does a shot told to hold its place leave it "
     "(hold: true; drift above 0.85), and does a shot without lines have speech (a note, not a problem, when the clip's own sound is muted). Returns {ok, "
     "problems: [{check, message, hint}], notes?, cut, drift, end_db, heard, match}. A clip that carries on from another is checked from the first frame it shows. The numbers say where to look: also look at the frames yourself "
     "(is the action there, are the people and things right). A Take with problems is made again with gen.run {scope: \"selected\", clips: [id], new_take: true}.",
     R"({"type":"object","properties":{"project":{"type":"string","description":"Path of the .attome project folder, or its prj_ ID"},
       "clip":{"type":"string","description":"A generative clip that has a Take"},
       "lines":{"type":"array","items":{"type":"string"},"description":"The lines spoken in the shot, in order. Default: the ones in the clip's prompt. An empty list: nobody speaks."},
       "hold":{"type":"boolean","description":"true for a shot told not to move its camera (a closer shot started inside a master): it must stay on the picture it starts on"},
       "cut_limit":{"type":"number","description":"Default 0.15, for a calm shot. 0.7 for fast action with flashes (they measure 0.1 to 0.45)."},
       "language":{"type":"string","description":"The language spoken, as a code (en, ar): default from the prompt, else auto"},
       "listen":{"type":"boolean","description":"Default true. false leaves the words out (faster)."}},"required":["project","clip"]})",
     &Impl::gen_check_take},
    {"models.list", "models", false,
     "The models this version can download, with their size, licence and what is already on disk (installed, partial, downloading, missing); "
     "the folder downloads go to with its free space, and the other folders that are looked in.",
     "", &Impl::models_list},
    {"models.fetch", "models", false,
     "Download a model from the catalog as a background job (units are bytes; follow it with jobs.get, stop it with jobs.cancel). "
     "A stopped or interrupted download continues from where it was; every file is checked against its SHA-256 before it is put in place.",
     R"({"type":"object","properties":{"id":{"type":"string","description":"An id from models.list"}},"required":["id"]})", &Impl::models_fetch},
    {"models.locate", "models", false,
     "Use model files that are already on this computer instead of downloading them: give the folder they are in (a ComfyUI "
     "folder, its models folder, or a folder of the files themselves). Returns how many of the catalog's files were found there "
     "(of one model with id) and, with id, the bytes still to download. A folder that holds some is remembered and looked in from then on.",
     R"({"type":"object","properties":{"folder":{"type":"string"},"id":{"type":"string","description":"An id from models.list"}},"required":["folder"]})",
     &Impl::models_locate},
    {"models.forget_folder", "models", false, "Stop looking for model files in a folder given to models.locate. Nothing is deleted.",
     R"({"type":"object","properties":{"folder":{"type":"string"}},"required":["folder"]})", &Impl::models_forget_folder},
    {"models.set_folder", "models", false,
     "Choose the folder downloads go to (for example on a drive with more room); \"\" goes back to the default one. Models in the "
     "folder used before stay usable. The choice is remembered.",
     R"({"type":"object","properties":{"folder":{"type":"string"}},"required":["folder"]})", &Impl::models_set_folder},
    {"jobs.get", "core", false, "State and progress of a job.",
     R"({"type":"object","properties":{"job_id":{"type":"string"}},"required":["job_id"]})", &Impl::jobs_get},
    {"jobs.cancel", "core", false, "Stop a running job.",
     R"({"type":"object","properties":{"job_id":{"type":"string"}},"required":["job_id"]})", &Impl::jobs_cancel},
    {"tools.list", "core", false, "The Tools this engine offers, with their parameter schemas.", "",
     &Impl::tools_list},
    {"daemon.hello", "daemon", false, "Protocol handshake.", "", &Impl::daemon_hello},
    {"daemon.status", "daemon", false, "Open projects, uptime and settings.", "", &Impl::daemon_status},
    {"daemon.shutdown", "daemon", true, "Save everything and stop the daemon.", "", &Impl::daemon_shutdown},
    {"profile.get", "daemon", false, "Zone timings of every engine thread. reset: true zeroes them afterwards.",
     R"({"type":"object","properties":{"reset":{"type":"boolean"}}})", &Impl::profile_get},
    {"profile.reset", "daemon", false, "Zero the profiler statistics.", "", &Impl::profile_reset},
    {"profile.set", "daemon", false, "Switch the profiler on or off at run time.",
     R"({"type":"object","properties":{"enabled":{"type":"boolean"}},"required":["enabled"]})", &Impl::profile_set},
};


std::span<const Engine::Impl::Tool> Engine::Impl::tools() { return kTools; }

} // namespace atm::api
