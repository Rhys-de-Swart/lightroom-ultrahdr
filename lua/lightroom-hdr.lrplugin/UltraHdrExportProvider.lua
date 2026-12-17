--[[----------------------------------------------------------------------------

UltraHdrExportProvider.lua

Adds "UltraHDR" to the Export dialog's "Export To" menu.

You export the SDR photos. Lightroom renders each one to its final location with
the normal Export settings (location, naming, JPEG quality, colour space, sizing,
metadata, watermark), so all of it is remembered and can be saved in a preset.
For each photo the plugin then finds its HDR sibling (a virtual copy, or the
original, with HDR on), renders that as a matching 32-bit TIFF and replaces the
rendered file with the merged one:
  * JPEG: Lightroom renders the SDR JPEG and the gain map is added to it. The SDR
    image data is not re-encoded.
  * AVIF: Lightroom renders the SDR edit as a 16-bit TIFF, which uhdrtool encodes
    to AVIF with the gain map, then deletes. File Settings shows TIFF meanwhile.

------------------------------------------------------------------------------]]

local LrDialogs   = import 'LrDialogs'
local LrFileUtils = import 'LrFileUtils'
local LrPathUtils = import 'LrPathUtils'
local LrTasks     = import 'LrTasks'
local LrView      = import 'LrView'

local RenditionClassifier = require 'RenditionClassifier'
local Exporter            = require 'Exporter'
local BinaryLocator       = require 'BinaryLocator'
local ToolRunner          = require 'ToolRunner'

local bind = LrView.bind
local provider = {}

provider.hideSections     = { 'video' }
-- TIFF is how AVIF output is rendered; the format choice keeps the two in step.
provider.allowFileFormats = { 'JPEG', 'TIFF' }
provider.canExportVideo   = false

provider.exportPresetFields = {
	{ key = 'uhdr_format',         default = 'jpeg' },   -- 'jpeg' or 'avif'
	{ key = 'uhdr_avifQuality',    default = 80 },
	{ key = 'uhdr_hdrColorSpace',  default = 'match' },
	{ key = 'uhdr_gainmapQuality', default = 95 },
	{ key = 'uhdr_gainmapScale',   default = 1 },
	{ key = 'uhdr_plainIfNoHdr',   default = false },
	{ key = 'uhdr_instagramCrop',  default = false },
	-- The Image Sizing settings from before the Instagram option was ticked, so
	-- unticking it can put them back. Empty when there is nothing to restore.
	{ key = 'uhdr_savedSize',      default = '' },
}

-- "Match SDR": the HDR space with the same primaries as the SDR JPEG's.
local MATCHING_HDR = {
	sRGB      = 'sRGB_hdr',
	DisplayP3 = 'p3_hdr',
	Rec2020   = 'Rec2020_hdr',
}

-- The photo shapes (width / height) Instagram shows without cropping them itself.
local INSTAGRAM_MIN_ASPECT = 3 / 4
local INSTAGRAM_MAX_ASPECT = 1.91

-- Instagram's limit is on width, so every photo is rendered 1080 px wide whatever
-- its orientation, then cropped. The height is only there because Lightroom asks
-- for one; it is tall enough never to be what limits the size.
local INSTAGRAM_SIZE = {
	LR_size_doConstrain        = true,
	LR_size_userWantsConstrain = true,
	LR_size_doNotEnlarge       = true,
	LR_size_resizeType         = 'wh',
	LR_size_units              = 'pixels',
	LR_size_maxWidth           = 1080,
	LR_size_maxHeight          = 8000,
}

local SIZE_KEYS = {}
for key in pairs(INSTAGRAM_SIZE) do SIZE_KEYS[#SIZE_KEYS + 1] = key end
table.sort(SIZE_KEYS)

-- The Image Sizing controls a person can see. If any of them no longer shows the
-- Instagram size, they have chosen their own.
local VISIBLE_SIZE_KEYS = {
	'LR_size_doConstrain', 'LR_size_resizeType', 'LR_size_units',
	'LR_size_maxWidth', 'LR_size_maxHeight',
}

local function applyInstagramSize(settings)
	for key, value in pairs(INSTAGRAM_SIZE) do settings[key] = value end
end

local function showsInstagramSize(props)
	for _, key in ipairs(VISIBLE_SIZE_KEYS) do
		if props[key] ~= INSTAGRAM_SIZE[key] then return false end
	end
	return true
end

-- Preset fields hold only simple values, so the sizing is kept as a string such as
-- "LR_size_doConstrain=btrue;LR_size_maxWidth=n2048;LR_size_units=spixels".
local function serializeSize(props)
	local parts = {}
	for _, key in ipairs(SIZE_KEYS) do
		local value = props[key]
		local kind = type(value)
		if kind == 'boolean' or kind == 'number' or kind == 'string' then
			parts[#parts + 1] = key .. '=' .. kind:sub(1, 1) .. tostring(value)
		end
	end
	return table.concat(parts, ';')
end

local function restoreSize(props, saved)
	for key, kind, text in saved:gmatch('([%w_]+)=(%a)([^;]*)') do
		local value = text
		if kind == 'b' then value = (text == 'true')
		elseif kind == 'n' then value = tonumber(text) end
		props[key] = value
	end
end

local BAD_COLOR_SPACE = "UltraHDR needs sRGB, Display P3 or Rec. 2020. "
	.. "Change Color Space under File Settings."

-- Settings that change the pixel grid or draw on the image. Both renditions must
-- get the same ones or the gain map won't line up.
local CARRIED_KEYS = {
	'LR_size_doConstrain', 'LR_size_userWantsConstrain', 'LR_size_doNotEnlarge',
	'LR_size_resizeType', 'LR_size_maxWidth', 'LR_size_maxHeight',
	'LR_size_megapixels', 'LR_size_percentage', 'LR_size_units',
	'LR_size_resolution', 'LR_size_resolutionUnits',
	'LR_outputSharpeningOn', 'LR_outputSharpeningMedia', 'LR_outputSharpeningLevel',
	'LR_useWatermark', 'LR_watermarking_id',
}

--------------------------------------------------------------------------------
-- Dialog

local function checkColorSpace(props)
	local cs = props.LR_export_colorSpace
	if cs == nil or MATCHING_HDR[cs] then
		props.LR_cantExportBecause = nil
	else
		props.LR_cantExportBecause = BAD_COLOR_SPACE
	end
end

-- Set while the plugin itself changes Image Sizing, so the size observer doesn't
-- take a half-applied size for a change the person made.
local changingSize = false

local function setSize(props, fn)
	changingSize = true
	local ok, err = pcall(fn)
	changingSize = false
	if not ok then error(err, 0) end
end

--[[
The Instagram checkbox and Image Sizing stay in step, so either one turns the
option off:
  * Ticking it shows the Instagram size in Image Sizing and remembers the size
    that was there.
  * Unticking it puts that size back, or turns Resize to Fit off if there is none.
  * Changing Image Sizing by hand unticks it and keeps the new size.
]]
local function instagramToggled(props)
	if props.uhdr_instagramCrop then
		if not showsInstagramSize(props) then props.uhdr_savedSize = serializeSize(props) end
		setSize(props, function() applyInstagramSize(props) end)
	elseif showsInstagramSize(props) then
		local saved = props.uhdr_savedSize
		setSize(props, function()
			if type(saved) == 'string' and saved ~= '' then restoreSize(props, saved) end
			if showsInstagramSize(props) then props.LR_size_doConstrain = false end
		end)
		props.uhdr_savedSize = ''
	end
end

local function sizeChanged(props)
	if changingSize or not props.uhdr_instagramCrop then return end
	if not showsInstagramSize(props) then
		props.uhdr_savedSize = ''
		props.uhdr_instagramCrop = false
	end
end

-- Lightroom renders the SDR half, so HDR Output must stay off. Untick it right
-- away instead of ignoring it silently at export time.
local function keepHdrOutputOff(props)
	if props.LR_enableHDRDisplay then props.LR_enableHDRDisplay = false end
end

-- The format choice and File Settings' Image Format stay in step: AVIF output
-- is rendered as a 16-bit TIFF first.
local function formatChosen(props)
	local avif = props.uhdr_format == 'avif'
	local want = avif and 'TIFF' or 'JPEG'
	if props.LR_format ~= want then props.LR_format = want end
	if avif then
		if props.LR_export_bitDepth ~= 16 then props.LR_export_bitDepth = 16 end
		-- Instagram only takes JPEG, and the lossless crop is JPEG only.
		if props.uhdr_instagramCrop then props.uhdr_instagramCrop = false end
	end
end

local function fileFormatChanged(props)
	local want = props.LR_format == 'TIFF' and 'avif' or 'jpeg'
	if props.uhdr_format ~= want then props.uhdr_format = want end
end

function provider.startDialog(props)
	props:addObserver('uhdr_format', formatChosen)
	props:addObserver('LR_format', fileFormatChanged)
	formatChosen(props)
	props:addObserver('LR_export_colorSpace', checkColorSpace)
	checkColorSpace(props)
	props:addObserver('LR_enableHDRDisplay', keepHdrOutputOff)
	keepHdrOutputOff(props)
	props:addObserver('uhdr_instagramCrop', instagramToggled)
	for _, key in ipairs(VISIBLE_SIZE_KEYS) do props:addObserver(key, sizeChanged) end
	-- Also clears an Instagram size left behind by earlier versions of the plugin.
	instagramToggled(props)
end

-- Lightroom renders the SDR half; make sure it really is a plain SDR JPEG even if
-- HDR Output was left ticked by an earlier export.
function provider.updateExportSettings(settings)
	if settings.uhdr_format == 'avif' then
		settings.LR_format          = 'TIFF'
		settings.LR_export_bitDepth = 16
		-- Both spellings: Exporter.lua uses the second, the SDK docs the first.
		settings.LR_tiff_compressionMethod = 'compressionMethod_None'
		settings.LRtiff_compressionMethod  = 'compressionMethod_None'
	else
		settings.LR_format = 'JPEG'
		if settings.uhdr_instagramCrop then applyInstagramSize(settings) end
	end
	settings.LR_enableHDRDisplay     = false
	settings.LR_maximumCompatibility = false
end

function provider.sectionsForTopOfDialog(f, props)
	local labelWidth = LrView.share 'uhdr_label'
	local isAvif = bind { key = 'uhdr_format', transform = function(v) return v == 'avif' end }
	local isJpeg = bind { key = 'uhdr_format', transform = function(v) return v ~= 'avif' end }
	local function label(title)
		return f:static_text { title = title, alignment = 'right', width = labelWidth }
	end
	return {
		{
			title = "UltraHDR",
			bind_to_object = props,
			spacing = f:control_spacing(),

			f:static_text {
				title = "Select your SDR photos. Each one is merged with its HDR virtual copy, "
					.. "which is found automatically.\nThe settings below apply to the final file. "
					.. "The HDR copy is rendered to match: same size, sharpening and watermark.",
				width_in_chars = 60,
				height_in_lines = 3,
				fill_horizontal = 1,
			},
			f:row {
				label "Format:",
				f:popup_menu {
					value = bind 'uhdr_format',
					items = {
						{ title = "UltraHDR JPEG (works everywhere)", value = 'jpeg' },
						{ title = "AVIF with gain map (smaller, 10-bit)", value = 'avif' },
					},
				},
			},
			f:row {
				label "AVIF quality:",
				f:edit_field {
					value = bind 'uhdr_avifQuality',
					width_in_digits = 4, min = 1, max = 100, precision = 0,
					enabled = isAvif,
					tooltip = "Quality of the SDR image in the AVIF. The gain map has "
						.. "its own quality below.",
				},
				f:static_text { title = "(1–100)", enabled = isAvif },
			},
			f:static_text {
				title = "For AVIF, Lightroom first renders a 16-bit TIFF, so File Settings "
					.. "shows TIFF. Only its Color Space applies.",
				visible = isAvif,
				width_in_chars = 60,
				fill_horizontal = 1,
			},
			f:row {
				label "HDR color space:",
				f:popup_menu {
					value = bind 'uhdr_hdrColorSpace',
					tooltip = "Colour space of the HDR version. Match SDR uses the "
						.. "Color Space set under File Settings.",
					items = {
						{ title = "Match SDR (recommended)", value = 'match' },
						{ title = "HDR sRGB (Rec. 709)",     value = 'sRGB_hdr' },
						{ title = "HDR Display P3",          value = 'p3_hdr' },
						{ title = "HDR Rec. 2020",           value = 'Rec2020_hdr' },
					},
				},
			},
			f:row {
				label "Gain map quality:",
				f:edit_field {
					value = bind 'uhdr_gainmapQuality',
					width_in_digits = 4, min = 1, max = 100, precision = 0,
					tooltip = "Quality of the gain map only. For JPEG, the SDR image "
						.. "keeps the Quality set under File Settings.",
				},
				f:static_text { title = "(1–100)" },
			},
			f:row {
				label "Gain map resolution:",
				f:popup_menu {
					value = bind 'uhdr_gainmapScale',
					tooltip = "A smaller gain map makes a smaller file. The SDR image "
						.. "is always full size.",
					items = {
						{ title = "Full",                    value = 1 },
						{ title = "Half (smaller file)",     value = 2 },
						{ title = "Quarter (smallest file)", value = 4 },
					},
				},
			},
			f:checkbox {
				title = "Export photos without an HDR copy as normal JPEGs",
				value = bind 'uhdr_plainIfNoHdr',
			},
			f:checkbox {
				title = "Make it work on Instagram (1080 px wide, 3:4 to 1.91:1; JPEG only)",
				tooltip = "Resizes to 1080 px wide, center-crops anything taller than 3:4 "
					.. "or wider than 1.91:1, and keeps the HDR version at least as "
					.. "bright as the SDR one everywhere. Instagram shows the photo in SDR "
					.. "if any part of the HDR version is darker.",
				value = bind 'uhdr_instagramCrop',
				enabled = isJpeg,
			},
			f:static_text {
				title = "Image Sizing is set for Instagram. Untick this to get your own "
					.. "sizing back, or change Image Sizing to use it instead. Areas "
					.. "where the HDR copy is darker than the SDR edit show at SDR "
					.. "brightness.",
				visible = bind 'uhdr_instagramCrop',
				width_in_chars = 60,
				fill_horizontal = 1,
			},
			f:static_text {
				title = "Limit File Size only applies to the SDR image. The gain map is "
					.. "added afterwards, so the final file will be larger.",
				visible = bind {
					keys = { 'LR_jpeg_useLimitSize', 'uhdr_format' },
					operation = function(_, values)
						return values.LR_jpeg_useLimitSize == true and values.uhdr_format ~= 'avif'
					end,
				},
				width_in_chars = 60,
				fill_horizontal = 1,
			},
		},
	}
end

--------------------------------------------------------------------------------
-- Pairing

-- The original plus all its virtual copies.
local function family(photo)
	local master = photo
	if photo:getRawMetadata('isVirtualCopy') then
		master = photo:getRawMetadata('masterPhoto') or photo
	end
	local members = { master }
	for _, copy in ipairs(master:getRawMetadata('virtualCopies') or {}) do
		members[#members + 1] = copy
	end
	return members
end

local function displayName(photo)
	local name = photo:getFormattedMetadata('fileName') or "photo"
	local copy = photo:getFormattedMetadata('copyName')
	if copy and copy ~= "" then name = name .. " (" .. copy .. ")" end
	return name
end

--[[
Decide what happens to every selected photo. HDR photos, and SDR photos that
can't be merged, are removed from the session so Lightroom never renders them.
Returns jobs (SDR photo id -> HDR photo, or false for a plain JPEG) and a list of
human-readable reasons for anything skipped.
]]
local function planExport(session, plainIfNoHdr)
	local photos, selected, isHdr = {}, {}, {}
	for photo in session:photosToExport() do
		photos[#photos + 1] = photo
		selected[photo.localIdentifier] = true
	end
	local function hdr(photo)
		local id = photo.localIdentifier
		if isHdr[id] == nil then isHdr[id] = RenditionClassifier.isHdr(photo) end
		return isHdr[id]
	end

	local jobs, skipped = {}, {}
	local function skip(photo, why)
		skipped[#skipped + 1] = displayName(photo) .. ": " .. why
	end

	for _, photo in ipairs(photos) do
		if hdr(photo) then
			session:removePhoto(photo)
			local sdrSelected = false
			for _, member in ipairs(family(photo)) do
				if selected[member.localIdentifier] and not hdr(member) then sdrSelected = true end
			end
			if not sdrSelected then
				skip(photo, "this is an HDR version. Select its SDR version instead.")
			end
		else
			local all, chosen = {}, {}
			for _, member in ipairs(family(photo)) do
				if hdr(member) then
					all[#all + 1] = member
					if selected[member.localIdentifier] then chosen[#chosen + 1] = member end
				end
			end
			local match = (#chosen == 1 and chosen[1]) or (#all == 1 and all[1]) or nil
			if match then
				jobs[photo.localIdentifier] = match
			elseif #all == 0 and plainIfNoHdr then
				jobs[photo.localIdentifier] = false
			else
				session:removePhoto(photo)
				skip(photo, #all == 0 and "no HDR virtual copy found."
					or "it has several HDR copies. Select the one to use as well.")
			end
		end
	end
	return jobs, skipped
end

--------------------------------------------------------------------------------
-- Export

local function deleteIfPresent(path)
	if path and LrFileUtils.exists(path) then LrFileUtils.delete(path) end
end

local function isAvif(props) return props.uhdr_format == 'avif' end

-- Where the finished file goes. For JPEG that is the file Lightroom rendered. For
-- AVIF it is the TIFF's name with the extension changed (in the same case), made
-- unique unless Existing Files is set to overwrite.
local function finalPath(sdrPath, props)
	if not isAvif(props) then return sdrPath end
	local ext = sdrPath:match('%.(%a+)$')
	local path = LrPathUtils.removeExtension(sdrPath)
		.. ((ext and ext == ext:upper()) and '.AVIF' or '.avif')
	if LrFileUtils.exists(path) and props.LR_collisionHandling ~= 'overwrite' then
		path = LrFileUtils.chooseUniqueFileName(path)
	end
	return path
end

-- Run uhdrtool with `spec` and replace `sdrPath` with its output. The tool writes
-- next to the destination first, so a failure can't leave a half-written file
-- under the final name. Returns ok, err.
local function replaceWithOutput(sdrPath, spec, props, scratch)
	local final = finalPath(sdrPath, props)
	spec.sdr     = sdrPath
	spec.out     = LrPathUtils.removeExtension(final) .. (isAvif(props) and "_merging.avif" or "_merging.jpg")
	spec.logPath = LrPathUtils.child(scratch, "uhdrtool.log")
	if isAvif(props) then
		spec.format  = 'avif'
		spec.quality = math.floor(tonumber(props.uhdr_avifQuality) or 80)
		spec.sgamut  = ToolRunner.SGAMUT[props.LR_export_colorSpace]
	elseif props.uhdr_instagramCrop then
		spec.minAspect, spec.maxAspect = INSTAGRAM_MIN_ASPECT, INSTAGRAM_MAX_ASPECT
		-- Instagram shows the photo in SDR if the gain map darkens anything.
		if spec.hdr then spec.neverDarker = true end
	end

	local result = ToolRunner.run(spec)
	deleteIfPresent(spec.hdr)   -- often several hundred MB; don't hold it for the batch
	if not (result.ok and LrFileUtils.exists(spec.out)) then
		deleteIfPresent(spec.out)
		return false, result.message or "uhdrtool failed."
	end

	deleteIfPresent(sdrPath)
	if final ~= sdrPath then deleteIfPresent(final) end   -- AVIF, overwriting
	local moved, moveErr = LrFileUtils.move(spec.out, final)
	if not moved then
		return false, "The finished file is at " .. spec.out .. " but couldn't be renamed. "
			.. tostring(moveErr or "")
	end
	return true
end

-- Finish one photo: merge it with `hdrPhoto`. If that is false, write a plain
-- AVIF, crop the JPEG for Instagram, or leave the JPEG as it is. Returns ok, err.
local function finishPhoto(sdrPath, hdrPhoto, props, binary, scratch)
	if not hdrPhoto then
		if not (isAvif(props) or props.uhdr_instagramCrop) then return true end
		return replaceWithOutput(sdrPath, { binary = binary }, props, scratch)
	end

	local sdrSpace = props.LR_export_colorSpace
	local hdrSpace = props.uhdr_hdrColorSpace
	if not Exporter.HDR_COLORSPACE[hdrSpace] then hdrSpace = MATCHING_HDR[sdrSpace] end

	local carried = {}
	for _, key in ipairs(CARRIED_KEYS) do carried[key] = props[key] end
	if props.uhdr_instagramCrop and not isAvif(props) then applyInstagramSize(carried) end

	local tiff, exportErr = Exporter.exportHdrTiff(hdrPhoto, "hdr", hdrSpace, nil,
		{ dir = scratch, settings = carried })
	if not tiff then
		return false, "Lightroom couldn't render the HDR copy. " .. tostring(exportErr or "")
	end

	return replaceWithOutput(sdrPath, {
		binary = binary,
		hdr    = tiff,
		cgamut = ToolRunner.CGAMUT[hdrSpace],
		sgamut = ToolRunner.SGAMUT[sdrSpace],
		gainmapQuality = math.floor(tonumber(props.uhdr_gainmapQuality) or 95),
		gainmapScale   = props.uhdr_gainmapScale or 1,
	}, props, scratch)
end

-- Keep the SDR render (JPEG, or the 16-bit TIFF for AVIF) after a failure, but
-- under a name that says what it is.
local function setAsideSdr(path)
	if not LrFileUtils.exists(path) then return "" end
	local aside = LrFileUtils.chooseUniqueFileName(
		LrPathUtils.removeExtension(path) .. "_SDR-only" .. (path:match('%.[^./]*$') or ".jpg"))
	if LrFileUtils.move(path, aside) then
		return "\nThe SDR render was kept as " .. LrPathUtils.leafName(aside) .. "."
	end
	return ""
end

function provider.processRenderedPhotos(functionContext, exportContext)
	local props   = exportContext.propertyTable
	local session = exportContext.exportSession

	if not MATCHING_HDR[props.LR_export_colorSpace] then
		LrDialogs.message("Cannot export UltraHDR", BAD_COLOR_SPACE, "warning")
		for photo in session:photosToExport() do session:removePhoto(photo) end
		return
	end
	local binary, binErr = BinaryLocator.resolve()
	if binErr then
		LrDialogs.message("Cannot export UltraHDR", binErr, "critical")
		for photo in session:photosToExport() do session:removePhoto(photo) end
		return
	end

	local jobs, skipped = planExport(session, props.uhdr_plainIfNoHdr)
	local total = session:countRenditions()

	if total > 0 then
		exportContext:configureProgress {
			title = total == 1 and "Exporting 1 UltraHDR photo"
				or ("Exporting " .. total .. " UltraHDR photos"),
		}
		-- One folder per export, so two exports running at once can't collide.
		local scratch = Exporter.newScratchDir()
		functionContext:addCleanupHandler(function()
			deleteIfPresent(LrPathUtils.child(scratch, "hdr.tif"))
			deleteIfPresent(LrPathUtils.child(scratch, "uhdrtool.log"))
			deleteIfPresent(scratch)
		end)

		for _, rendition in exportContext:renditions { stopIfCanceled = true } do
			local rendered, pathOrErr = rendition:waitForRender()
			local hdrPhoto = jobs[rendition.photo.localIdentifier]
			-- A failed SDR render is already reported by Lightroom.
			if rendered then
				local ran, ok, err = LrTasks.pcall(finishPhoto, pathOrErr, hdrPhoto, props,
					binary, scratch)
				if not ran then ok, err = false, tostring(ok) end
				if not ok then
					rendition:uploadFailed(err .. setAsideSdr(pathOrErr))
				end
			end
		end
	end

	if #skipped > 0 then
		LrDialogs.message(
			#skipped == 1 and "1 photo was skipped" or (#skipped .. " photos were skipped"),
			table.concat(skipped, "\n"), "warning")
	end
end

return provider
