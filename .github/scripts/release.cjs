const fs = require('node:fs');
const path = require('node:path');
const { createHash } = require('node:crypto');

const versionPattern = /^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$/;

function parseVersion(version) {
    const match = versionPattern.exec(version);
    if (!match) throw new Error(`Invalid release version: ${version}`);
    return match.slice(1).map(BigInt);
}

function compareVersions(left, right) {
    for (let i = 0; i < 3; ++i) {
        if (left[i] !== right[i]) return left[i] > right[i] ? -1 : 1;
    }
    return 0;
}

function selectVersion(tags, sha, bump, baseVersion, manual = false) {
    const index = ['major', 'minor', 'patch'].indexOf(bump);
    if (index === -1) throw new Error(`Invalid version increment: ${bump}`);
    parseVersion(baseVersion);
    const versions = tags
        .filter(tag => tag.name.startsWith('v') && versionPattern.test(tag.name.slice(1)))
        .map(tag => ({ ...tag, parts: parseVersion(tag.name.slice(1)) }))
        .sort((left, right) => compareVersions(left.parts, right.parts));
    const existing = versions.find(tag => tag.commit.sha === sha);
    if (existing && !manual) return existing.name.slice(1);
    if (!versions.length) return baseVersion;
    const next = [...versions[0].parts];
    next[index] += 1n;
    for (let i = index + 1; i < next.length; ++i) next[i] = 0n;
    return next.join('.');
}

async function findRelease(github, repo, tag) {
    try {
        return (await github.rest.repos.getReleaseByTag({ ...repo, tag })).data;
    } catch (error) {
        if (error.status !== 404) throw error;
    }
    // GitHub's getReleaseByTag returns 404 for draft releases; scan listReleases so
    // retries reuse an existing draft instead of creating duplicate drafts.
    if (github.paginate && github.rest?.repos?.listReleases) {
        const releases = await github.paginate(github.rest.repos.listReleases, {
            ...repo, per_page: 100,
        });
        return releases.find(release => release.tag_name === tag) || null;
    }
    return null;
}

function hasNewerVersionTag(tags, version) {
    const targetParts = parseVersion(version);
    return tags.some(candidate => candidate.name.startsWith('v') &&
        versionPattern.test(candidate.name.slice(1)) &&
        compareVersions(parseVersion(candidate.name.slice(1)), targetParts) < 0);
}

async function findRunTag(github, context, tags) {
    for (const tag of tags) {
        if (tag.commit.sha !== context.sha || !tag.name.startsWith('v') ||
            !versionPattern.test(tag.name.slice(1))) continue;
        const ref = await github.rest.git.getRef({ ...context.repo, ref: `tags/${tag.name}` });
        if (ref.data.object.type !== 'tag') continue;
        const annotated = await github.rest.git.getTag({
            ...context.repo, tag_sha: ref.data.object.sha,
        });
        if (annotated.data.message.split('\n').includes(`GitHub Actions run: ${context.runId}`)) {
            return tag.name;
        }
    }
    return null;
}

async function prepare({ github, context, core }) {
    const manifest = JSON.parse(fs.readFileSync(path.join(__dirname, '../../vcpkg.json'), 'utf8'));
    let version = manifest['version-string'];
    parseVersion(version);
    let tag = '';
    let shouldPublish = false;
    if (context.eventName === 'workflow_dispatch' &&
        context.ref === 'refs/heads/main') {
        const branch = await github.rest.repos.getBranch({ ...context.repo, branch: 'main' });
        if (branch.data.commit.sha === context.sha) {
            const tags = await github.paginate(github.rest.repos.listTags, {
                ...context.repo, per_page: 100,
            });
            // Manual releases may bump the same commit, but rerunning one run must keep its tag.
            const retryTag = await findRunTag(github, context, tags);
            version = retryTag ? retryTag.slice(1) : selectVersion(
                tags, context.sha, process.env.VERSION_BUMP, version,
                context.eventName === 'workflow_dispatch',
            );
            tag = retryTag || `v${version}`;
            const release = await findRelease(github, context.repo, tag);
            const newerTag = hasNewerVersionTag(tags, version);
            shouldPublish = (!release || release.draft) && !newerTag;
            if (newerTag) core.info(`A newer version than ${tag} exists; skipping this obsolete release`);
            else core.info(shouldPublish ? `Preparing ${tag}` : `${tag} is already published; skipping release`);
        } else {
            core.info('This run is no longer the main tip; running CI without publishing an old commit');
        }
    }
    core.setOutput('version', version);
    core.setOutput('tag', tag);
    core.setOutput('publish', String(shouldPublish));
    await core.summary.addHeading('Release plan')
        .addRaw(`Version: ${version}\n\nPublish: ${shouldPublish}\n\nCommit: ${context.sha}\n`)
        .write();
}

function archiveNames(version) {
    parseVersion(version);
    return [
        `cmint-${version}-windows-x86_64.zip`,
        `cmint-${version}-windows-arm64.zip`,
        `cmint-${version}-linux-x86_64.tar.gz`,
        `cmint-${version}-linux-arm64.tar.gz`,
        `cmint-${version}-macos-arm64.tar.gz`,
    ].sort();
}

async function publish({ github, context, core }) {
    if (context.eventName !== 'workflow_dispatch' ||
        context.ref !== 'refs/heads/main') {
        throw new Error('Only manual runs on main may publish releases');
    }
    const version = process.env.RELEASE_VERSION;
    const tag = process.env.RELEASE_TAG;
    const names = archiveNames(version);
    if (tag !== `v${version}`) throw new Error('Release tag and binary version differ');
    const directory = path.resolve('dist');
    const actual = fs.readdirSync(directory).sort();
    if (JSON.stringify(actual) !== JSON.stringify(names)) {
        throw new Error(`Expected exactly five release archives: ${names}; found: ${actual}`);
    }
    const checksums = names.map(name => {
        const data = fs.readFileSync(path.join(directory, name));
        if (!data.length) throw new Error(`Empty release archive: ${name}`);
        return `${createHash('sha256').update(data).digest('hex')}  ${name}\n`;
    }).join('');
    fs.writeFileSync(path.join(directory, 'SHA256SUMS.txt'), checksums);
    names.push('SHA256SUMS.txt');

    const repo = context.repo;
    let ref;
    try {
        ref = await github.rest.git.getRef({ ...repo, ref: `tags/${tag}` });
    } catch (error) {
        if (error.status !== 404) throw error;
    }
    if (ref) {
        const commit = await github.rest.repos.getCommit({ ...repo, ref: tag });
        if (commit.data.sha !== context.sha) {
            throw new Error(`${tag} points to a different commit; refusing to overwrite it`);
        }
    }

    let release = await findRelease(github, repo, tag);
    if (release && !release.draft) throw new Error(`${tag} is already public; refusing to replace its assets`);
    if (!release) {
        release = (await github.rest.repos.createRelease({
            ...repo, tag_name: tag, target_commitish: context.sha,
            name: `cmint ${tag}`, draft: true, prerelease: false, generate_release_notes: true,
        })).data;
    }
    const assets = await github.paginate(github.rest.repos.listReleaseAssets, {
        ...repo, release_id: release.id, per_page: 100,
    });
    if (assets.some(asset => !names.includes(asset.name))) {
        throw new Error(`${tag} draft contains unexpected assets; inspect it before retrying`);
    }
    for (const name of names) {
        const previous = assets.find(asset => asset.name === name);
        if (previous) await github.rest.repos.deleteReleaseAsset({ ...repo, asset_id: previous.id });
        await github.rest.repos.uploadReleaseAsset({
            ...repo, release_id: release.id, name,
            headers: { 'content-type': 'application/octet-stream' },
            data: fs.readFileSync(path.join(directory, name)),
        });
    }
    const uploaded = await github.paginate(github.rest.repos.listReleaseAssets, {
        ...repo, release_id: release.id, per_page: 100,
    });
    if (JSON.stringify(uploaded.map(asset => asset.name).sort()) !== JSON.stringify([...names].sort()) ||
        uploaded.some(asset => asset.state !== 'uploaded' ||
            asset.size !== fs.statSync(path.join(directory, asset.name)).size)) {
        throw new Error('Release assets are incomplete; leaving the release as a draft');
    }
    if (!ref) {
        const annotated = await github.rest.git.createTag({
            ...repo, tag, object: context.sha, type: 'commit',
            message: `cmint ${tag}\nGitHub Actions run: ${context.runId}\n`,
        });
        await github.rest.git.createRef({
            ...repo, ref: `refs/tags/${tag}`, sha: annotated.data.sha,
        });
    }
    let makeLatest = 'true';
    if (github.rest?.repos?.getBranch) {
        const branch = await github.rest.repos.getBranch({ ...repo, branch: 'main' });
        if (branch?.data?.commit?.sha && branch.data.commit.sha !== context.sha) {
            core.warning('main has moved since prepare(); keeping tag-based latest selection');
        }
    }
    if (github.paginate && github.rest?.repos?.listTags) {
        const latestTags = await github.paginate(github.rest.repos.listTags, {
            ...repo, per_page: 100,
        });
        if (hasNewerVersionTag(latestTags, version)) {
            makeLatest = 'false';
        }
    }
    const published = await github.rest.repos.updateRelease({
        ...repo, release_id: release.id, draft: false, make_latest: makeLatest,
    });
    core.info(`Published ${published.data.html_url}`);
    await core.summary.addHeading(`Published ${tag}`)
        .addLink('Download binaries', published.data.html_url).write();
}

module.exports = { selectVersion, findRelease, findRunTag, archiveNames, prepare, publish };
