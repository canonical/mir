const fs = require("node:fs");

const certPath = process.env.PROXY_CA_CERT;
if (!certPath) {
    throw new Error("PROXY_CA_CERT is not set");
}
if (!process.env.GITHUB_STATE) {
    throw new Error("GITHUB_STATE is not set");
}

fs.appendFileSync(process.env.GITHUB_STATE, `proxy_ca_cert=${certPath}\n`);
