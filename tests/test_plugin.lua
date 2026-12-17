-- Runs the Export dialog integration against a fake Lightroom SDK, with the real
-- uhdrtool. Needs Lua 5.1 (what Lightroom embeds) and a macOS or Linux shell.
--     python3 tests/run_plugin_test.py
local ROOT, FIX, TMP = arg[1], arg[2], arg[3]
package.path = ROOT .. '/lua/lightroom-hdr.lrplugin/?.lua'
WIN_ENV, MAC_ENV, _PLUGIN, LOC = false, true, { path = TMP .. '/plugin' }, function(s) return s end

local function q(s) return "'" .. s:gsub("'", "'\\''") .. "'" end
local function exists(p) local f = io.open(p) if f then f:close() end return f ~= nil end
local function read(p) local f = io.open(p, 'rb') local s = f:read('*a') f:close() return s end

local messages, hdrExports, sdk = {}, {}, {}
sdk.LrPathUtils = {
	child = function(a, b) return a .. '/' .. b end,
	removeExtension = function(p) return (p:gsub('%.[^./]*$', '')) end,
	leafName = function(p) return p:match('[^/]*$') end,
	getStandardFilePath = function() return TMP .. '/temp' end,
}
sdk.LrFileUtils = {
	exists = exists, readFile = read,
	delete = function(p) assert(os.execute('rm -d ' .. q(p)) == 0, 'delete ' .. p) return true end,
	move = function(a, b) assert(not exists(b)) return os.execute('mv ' .. q(a) .. ' ' .. q(b)) == 0 end,
	createAllDirectories = function(p) os.execute('mkdir -p ' .. q(p)) end,
	chooseUniqueFileName = function(p)
		local base, ext = p:match('^(.-)(%.[^./]*)$')
		local n, r = 1, p
		while exists(r) do n = n + 1; r = (base or p) .. '-' .. n .. (ext or '') end
		return r
	end,
}
sdk.LrTasks = { execute = os.execute, pcall = pcall }
sdk.LrDialogs = { message = function(a, b) messages[#messages + 1] = a .. ' | ' .. tostring(b) end }
sdk.LrView = { bind = function(k) return k end, share = function(k) return k end }
sdk.LrExportSession = function(a)
	hdrExports[#hdrExports + 1] = a.exportSettings
	local photo, s, done = a.photosToExport[1], a.exportSettings, false
	return { renditions = function() return function()
		if done then return end
		done = true
		return 1, { waitForRender = function()
			if photo.broken then return false, 'render error' end
			local p = s.LR_export_destinationPathPrefix .. '/' .. s.LR_tokenCustomString .. '.tif'
			os.execute('cp ' .. q(FIX .. '/' .. (photo.tif or 'hdr.tif')) .. ' ' .. q(p))
			return true, p
		end }
	end end }
end
function import(name) return assert(sdk[name], 'no fake for ' .. name) end

local nextId = 0
local function photo(name, hdr, master, extra)
	nextId = nextId + 1
	local p = { localIdentifier = nextId, name = name, copies = {} }
	for k, v in pairs(extra or {}) do p[k] = v end
	if master then table.insert(master.copies, p) end
	function p:getRawMetadata(k)
		if k == 'isVirtualCopy' then return master ~= nil end
		if k == 'masterPhoto' then return master end
		if k == 'virtualCopies' then return p.copies end
		error(k)
	end
	function p:getFormattedMetadata(k)
		if k == 'fileName' then return (master or p).name end
		return master and name or ''
	end
	function p:getDevelopSettings() return { HDREditMode = hdr and 1 or nil } end
	return p
end

local provider = require 'UltraHdrExportProvider'
local OUT = TMP .. '/out'

-- Export `photos`; returns what Lightroom would report and the files produced.
local function export(photos, overrides)
	messages, hdrExports = {}, {}
	os.execute(('rm -rf %s %s; mkdir -p %s %s'):format(q(OUT), q(TMP .. '/temp'), q(OUT), q(TMP .. '/temp')))
	local settings = { LR_export_colorSpace = 'DisplayP3', LR_enableHDRDisplay = true }
	for _, f in ipairs(provider.exportPresetFields) do settings[f.key] = f.default end
	for k, v in pairs(overrides or {}) do settings[k] = v end
	provider.updateExportSettings(settings)
	assert(settings.LR_enableHDRDisplay == false)

	local list, failures, cleanups = {}, {}, {}
	for _, p in ipairs(photos) do list[#list + 1] = p end
	local session = {}
	function session:photosToExport()
		local snapshot, i = {}, 0
		for k, p in ipairs(list) do snapshot[k] = p end
		return function() i = i + 1 return snapshot[i] end
	end
	function session:removePhoto(p)
		for k, x in ipairs(list) do if x == p then table.remove(list, k) return end end
	end
	function session:countRenditions() return #list end
	provider.processRenderedPhotos(
		{ addCleanupHandler = function(_, f) cleanups[#cleanups + 1] = f end },
		{ propertyTable = settings, exportSession = session, configureProgress = function() end,
		  renditions = function()
			local i = 0
			return function()
				i = i + 1
				local p = list[i]
				if not p then return end
				return i, { photo = p,
					waitForRender = function()
						local o = OUT .. '/' .. p.name .. '.jpg'
						os.execute('cp ' .. q(FIX .. '/sdr.jpg') .. ' ' .. q(o))
						return true, o
					end,
					uploadFailed = function(_, m) failures[#failures + 1] = m end }
			end
		  end })
	for _, f in ipairs(cleanups) do f() end

	local files = {}
	local pipe = io.popen('ls ' .. q(OUT))
	for name in pipe:lines() do
		files[name] = read(OUT .. '/' .. name):find('hdrgm:Version', 1, true) and 'merged' or 'plain'
	end
	pipe:close()
	local left = io.popen('ls ' .. q(TMP .. '/temp') .. ' | wc -l'):read('*n')
	assert(left == 0, 'temp files left behind')
	return files, failures
end

local function test(name, fn) fn() print('ok  ' .. name) end
local function count(t) local n = 0 for _ in pairs(t) do n = n + 1 end return n end

local a = photo("Dec 05, it's $HOME A", false); local aHdr = photo('Copy 1', true, a)
local aFile = a.name .. '.jpg'
local lone = photo('Lone', false)
local two = photo('Two', false); photo('Copy 1', true, two); local second = photo('Copy 2', true, two)
local small = photo('Small', false); photo('Copy 1', true, small, { tif = 'small.tif' })
local bad = photo('Bad', false); photo('Copy 1', true, bad, { broken = true })
local hdrMaster = photo('Master', true); local sdrCopy = photo('SdrCopy', false, hdrMaster)

test('finds the HDR copy, matches its colour space', function()
	local f = export { a }
	assert(f[aFile] == 'merged' and count(f) == 1)
	assert(hdrExports[1].LR_export_colorSpace == 'p3_hdr')
end)
test('both selected exports once', function()
	local f = export { a, aHdr }
	assert(f[aFile] == 'merged' and count(f) == 1)
end)
test('HDR copy alone is refused with a reason', function()
	assert(count((export { aHdr })) == 0 and messages[1]:find('Select its SDR version'))
end)
test('works when the original is the HDR one', function() assert(export { sdrCopy }['SdrCopy.jpg'] == 'merged') end)
test('several HDR copies need a choice', function()
	assert(count((export { two })) == 0 and messages[1]:find('several HDR copies'))
	assert(export { two, second }['Two.jpg'] == 'merged')
end)
test('no HDR copy: skipped, or plain when allowed', function()
	assert(count((export { lone })) == 0 and messages[1]:find('no HDR virtual copy'))
	assert(export({ lone }, { uhdr_plainIfNoHdr = true })['Lone.jpg'] == 'plain')
end)
test('one failure is reported and does not stop the batch', function()
	local f, failures = export { small, bad, a }
	assert(f[aFile] == 'merged' and f['Small_SDR-only.jpg'] == 'plain' and f['Bad_SDR-only.jpg'] == 'plain')
	assert(failures[1]:find('dimension mismatch') and failures[2]:find('render error'))
end)
test('unsupported colour space is refused', function()
	assert(count((export({ a }, { LR_export_colorSpace = 'AdobeRGB' }))) == 0 and messages[1]:find('Display P3'))
end)
test('Instagram option sizes both renders', function()
	local f = export({ a, lone }, { uhdr_instagramCrop = true, uhdr_plainIfNoHdr = true })
	assert(f[aFile] == 'merged' and f['Lone.jpg'] == 'plain')
	assert(hdrExports[1].LR_size_maxWidth == 1080 and hdrExports[1].LR_size_resizeType == 'wh')
end)
test('dialog warns and fills in the size', function()
	local observers = {}
	local p = { LR_export_colorSpace = 'AdobeRGB', addObserver = function(_, k, f) observers[k] = f end }
	provider.startDialog(p)
	assert(p.LR_cantExportBecause and not p.LR_size_maxWidth)
	p.uhdr_instagramCrop = true; observers.uhdr_instagramCrop(p)
	assert(p.LR_size_maxWidth == 1080)
end)
print('all passed')
