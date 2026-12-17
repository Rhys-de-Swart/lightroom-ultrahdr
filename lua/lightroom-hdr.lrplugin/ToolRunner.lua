--[[----------------------------------------------------------------------------

ToolRunner.lua

Build and run the `uhdrtool` command line via LrTasks.execute.

Contract (design D8): all inputs and the output are plain CLI arguments —
    uhdrtool [--format avif] --hdr <tiff> --sdr <jpg or 16-bit tiff> --out <file>
                 [--cgamut N] [--sgamut N] [--quality Q] [--gainmap-quality Q]
                 [--gainmap-scale S]

Quoting: every path is wrapped in double quotes. On Windows the WHOLE command is
additionally wrapped in an outer pair of quotes, because cmd.exe strips one layer
(the classic `""a" "b""` behaviour). This matters here — paths can contain spaces.

Dry-run: if the binary is missing, return the exact command we WOULD run instead
of executing, so the Lua flow is fully testable before uhdrtool exists.

------------------------------------------------------------------------------]]

local LrTasks     = import 'LrTasks'
local LrFileUtils = import 'LrFileUtils'

local ToolRunner = {}

local function quote(s)
	if not WIN_ENV then
		-- Single quotes: the shell leaves $, ` and \ in file names alone.
		return "'" .. s:gsub("'", "'\\''") .. "'"
	end
	return '"' .. s .. '"'
end

-- Map a gamut name to the uhdrtool integer flag value.
ToolRunner.CGAMUT = { ["sRGB_hdr"] = 0, ["p3_hdr"] = 1, ["Rec2020_hdr"] = 2 }
ToolRunner.SGAMUT = { ["sRGB"] = 0, ["DisplayP3"] = 1, ["Rec2020"] = 2 }

--[[
Build the command string.
  spec = { binary=, hdr=, sdr=, out=, format=<'avif'?>, quality=<int?>, cgamut=<int?>,
           sgamut=<int?>, gainmapQuality=<int?>, gainmapScale=<int?>,
           minAspect=<number?>, maxAspect=<number?>, neverDarker=<bool?>,
           logPath=<file for the tool's output?> }
  Leave out `hdr` to only crop the SDR JPEG, or to write a plain AVIF.
]]
function ToolRunner.buildCommand(spec)
	local parts = {
		quote(spec.binary),
		"--sdr", quote(spec.sdr),
		"--out", quote(spec.out),
	}
	if spec.format then parts[#parts + 1] = "--format"; parts[#parts + 1] = spec.format end
	if spec.quality then parts[#parts + 1] = "--quality"; parts[#parts + 1] = tostring(spec.quality) end
	if spec.hdr then parts[#parts + 1] = "--hdr"; parts[#parts + 1] = quote(spec.hdr) end
	if spec.cgamut then parts[#parts + 1] = "--cgamut"; parts[#parts + 1] = tostring(spec.cgamut) end
	if spec.sgamut then parts[#parts + 1] = "--sgamut"; parts[#parts + 1] = tostring(spec.sgamut) end
	if spec.gainmapQuality then
		parts[#parts + 1] = "--gainmap-quality"; parts[#parts + 1] = tostring(spec.gainmapQuality)
	end
	if spec.gainmapScale then
		parts[#parts + 1] = "--gainmap-scale"; parts[#parts + 1] = tostring(spec.gainmapScale)
	end

	if spec.minAspect then
		parts[#parts + 1] = "--min-aspect"; parts[#parts + 1] = string.format("%.4f", spec.minAspect)
	end
	if spec.maxAspect then
		parts[#parts + 1] = "--max-aspect"; parts[#parts + 1] = string.format("%.4f", spec.maxAspect)
	end
	if spec.neverDarker then parts[#parts + 1] = "--never-darker" end
	if spec.logPath then
		parts[#parts + 1] = ">"; parts[#parts + 1] = quote(spec.logPath)
		parts[#parts + 1] = "2>&1"
	end

	local cmd = table.concat(parts, " ")
	if WIN_ENV then
		cmd = '"' .. cmd .. '"'   -- outer quotes for cmd.exe
	end
	return cmd
end

--[[
Run uhdrtool.
Returns a result table:
  { dryRun = true,  command = <string> }                         -- binary missing
  { ok = true,      command = <string> }                         -- exit 0
  { ok = false,     command = <string>, status = <int>,          -- non-zero exit
                    message = <string> }                         -- tool's own error

`binErr` is the BinaryLocator error (non-nil when the binary is absent).
]]
function ToolRunner.run(spec, binErr)
	local command = ToolRunner.buildCommand(spec)

	if binErr then
		return { dryRun = true, command = command, binErr = binErr }
	end

	local status = LrTasks.execute(command)
	if status == 0 then
		return { ok = true, command = command }
	end
	-- macOS returns the raw wait status: exit code 1 arrives as 256.
	if not WIN_ENV and status >= 256 then status = math.floor(status / 256) end

	local output = spec.logPath and LrFileUtils.exists(spec.logPath)
		and LrFileUtils.readFile(spec.logPath) or ""
	local message = output:match("error: (.-)%s*$") or output:match("^%s*(.-)%s*$")
	if message == "" then message = "uhdrtool failed (exit " .. tostring(status) .. ")." end
	return { ok = false, command = command, status = status, message = message }
end

return ToolRunner
