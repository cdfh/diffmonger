-- The pandoc filter of the website (cmake/site.cmake): what makes a page of
-- Markdown written for github.com a page of the site.
--
-- Links. The site keeps the source's layout (docs/a.md is
-- docs/a.html), so a relative link needs only its ".md" made ".html".
-- A link into the site by its published address (the metadata "site-url",
-- as https://cdfh.github.io/diffmonger/man/diffmonger-zfs-snapshot.html:
-- how Markdown links to a man page or to Proofs.pdf, which exist only in
-- the site) becomes
-- relative (the metadata "root" is the way from this page to the site's
-- root), so that a site built locally links to its own pages. A relative
-- link to a file that is not of the site (anything but README.md and what
-- is under the metadata "site-docs": a source file, a design document)
-- becomes a link to it in the repository (the metadata "repository-url").
-- No link is checked here: tools/site/check-links.sh checks the whole site.
--
-- Mathematics. GitHub's forms, $`x`$ and a code block of class "math",
-- which not every pandoc reads as mathematics (3.1.3 does not).
--
-- The page's title is its first heading.

local site_url, root, source, site_docs, repository_url

-- A relative path from the page, as a path from the repository's root.
local function from_root(path)
    local parts = {}
    for part in (source:match("^(.*/)") or ""):gmatch("[^/]+") do
        parts[#parts + 1] = part
    end
    for part in path:gmatch("[^/]+") do
        if part == ".." then
            parts[#parts] = nil
        elseif part ~= "." then
            parts[#parts + 1] = part
        end
    end
    return table.concat(parts, "/")
end

local function relative(target)
    if target:sub(1, #site_url) == site_url then
        local rest = target:sub(#site_url + 1)
        return root .. "/" .. (rest == "" and "index.html" or rest)
    end
    if target:match("^%a[%w+.-]*:") or target:match("^//") then
        return target
    end
    local path, fragment = target:match("^([^#]*)(.*)$")
    local file = from_root(path)
    if path ~= "" and file ~= "README.md" and file:sub(1, #site_docs + 1) ~= site_docs .. "/" then
        return repository_url .. file .. fragment
    end
    return path:gsub("%.md$", ".html") .. fragment
end

return {
    {
        Meta = function(meta)
            local function value(name)
                return pandoc.utils.stringify(assert(meta[name], "metadata " .. name .. " not given"))
            end
            site_url, root, source = value("site-url"), value("root"), value("source")
            site_docs, repository_url = value("site-docs"), value("repository-url")
        end,
    },
    {
        Link = function(link)
            link.target = relative(link.target)
            return link
        end,
        Math = function(math)
            local gfm = math.text:match("^`(.*)`$")
            if gfm then
                math.text = gfm
                return math
            end
        end,
        CodeBlock = function(block)
            if block.classes:includes("math") then
                return pandoc.Para { pandoc.Math("DisplayMath", block.text) }
            end
        end,
        Pandoc = function(document)
            for _, block in ipairs(document.blocks) do
                if block.t == "Header" then
                    document.meta.pagetitle = pandoc.utils.stringify(block.content)
                    break
                end
            end
            return document
        end,
    },
}
