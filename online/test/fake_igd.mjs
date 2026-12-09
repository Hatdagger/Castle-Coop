// A fake UPnP Internet Gateway Device, for testing Castle Coop's port mapping (src/online/net/upnp.cpp).
// Answers SSDP M-SEARCH, serves a device description with a WANIPConnection:1 service, and
// handles AddPortMapping / DeletePortMapping / GetExternalIPAddress, logging each mapping.
//   node online/test/fake_igd.mjs <ip of the interface to serve on> [--timed-only]
// --timed-only refuses permanent leases with error 725, like some routers.
// --iptables <wan interface> makes mappings real: each one adds a DNAT rule (run it inside the
// router's network namespace, as root).
import { execFileSync } from 'node:child_process';
import dgram from 'node:dgram';
import http from 'node:http';

const ip = process.argv[2] ?? '127.0.0.1';
const timedOnly = process.argv.includes('--timed-only');
const wanIf = process.argv.includes('--iptables') ? process.argv[process.argv.indexOf('--iptables') + 1] : null;
const dnat = (op, m) => {
  if (!wanIf) return;
  execFileSync('iptables', ['-t', 'nat', op, 'PREROUTING', '-i', wanIf, '-p', m.proto.toLowerCase(),
    '--dport', m.ext, '-j', 'DNAT', '--to-destination', `${m.client}:${m.port}`]);
};
const httpPort = 5000;
const service = 'urn:schemas-upnp-org:service:WANIPConnection:1';
const log = (...a) => console.log(new Date().toISOString().slice(11, 23), ...a);

const ssdp = dgram.createSocket({ type: 'udp4', reuseAddr: true });
ssdp.on('message', (msg, rinfo) => {
  const text = msg.toString();
  if (!text.startsWith('M-SEARCH')) return;
  const st = /\r\nST:\s*(.*)\r\n/i.exec(text)?.[1] ?? 'ssdp:all';
  log('M-SEARCH from', rinfo.address, st);
  const reply =
    'HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\n' +
    `ST: ${st}\r\nUSN: uuid:fake-igd::${st}\r\nEXT:\r\nSERVER: fake/1 UPnP/1.1 igd/1\r\n` +
    `LOCATION: http://${ip}:${httpPort}/rootDesc.xml\r\n\r\n`;
  ssdp.send(reply, rinfo.port, rinfo.address);
});
ssdp.bind(1900, () => ssdp.addMembership('239.255.255.250', ip));

const desc = `<?xml version="1.0"?>
<root xmlns="urn:schemas-upnp-org:device-1-0"><specVersion><major>1</major><minor>0</minor></specVersion>
<device><deviceType>urn:schemas-upnp-org:device:InternetGatewayDevice:1</deviceType><friendlyName>Fake IGD</friendlyName>
<serviceList><service><serviceType>urn:schemas-upnp-org:service:Layer3Forwarding:1</serviceType><controlURL>/ctl/L3F</controlURL></service></serviceList>
<deviceList><device><deviceType>urn:schemas-upnp-org:device:WANDevice:1</deviceType>
<deviceList><device><deviceType>urn:schemas-upnp-org:device:WANConnectionDevice:1</deviceType>
<serviceList><service><serviceType>${service}</serviceType><serviceId>urn:upnp-org:serviceId:WANIPConn1</serviceId>
<controlURL>/ctl/IPConn</controlURL><eventSubURL>/evt/IPConn</eventSubURL><SCPDURL>/WANIPCn.xml</SCPDURL></service></serviceList>
</device></deviceList></device></deviceList></device></root>`;

const mappings = new Map();
const tag = (x, t) => new RegExp(`<${t}>([^<]*)</${t}>`).exec(x)?.[1] ?? '';
const soap = (action, inner) =>
  `<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body>` +
  `<u:${action}Response xmlns:u="${service}">${inner}</u:${action}Response></s:Body></s:Envelope>`;
const fault = (code) =>
  `<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body><s:Fault>` +
  `<faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail><UPnPError xmlns="urn:schemas-upnp-org:control-1-0">` +
  `<errorCode>${code}</errorCode><errorDescription>error</errorDescription></UPnPError></detail></s:Fault></s:Body></s:Envelope>`;

http
  .createServer(async (req, res) => {
    let body = '';
    for await (const c of req) body += c;
    if (req.method === 'GET' && req.url === '/rootDesc.xml') {
      res.writeHead(200, { 'Content-Type': 'text/xml' });
      return res.end(desc);
    }
    const action = /#(\w+)"?$/.exec(req.headers.soapaction ?? '')?.[1];
    const reply = (status, xml) => {
      res.writeHead(status, { 'Content-Type': 'text/xml; charset="utf-8"' });
      res.end(xml);
    };
    if (action === 'AddPortMapping') {
      const m = {
        ext: tag(body, 'NewExternalPort'), proto: tag(body, 'NewProtocol'), client: tag(body, 'NewInternalClient'),
        port: tag(body, 'NewInternalPort'), lease: tag(body, 'NewLeaseDuration'), desc: tag(body, 'NewPortMappingDescription'),
      };
      if (timedOnly && m.lease === '0') {
        log('AddPortMapping refused (725, permanent lease)', JSON.stringify(m));
        return reply(500, fault(725));
      }
      const old = mappings.get(`${m.proto}/${m.ext}`);
      if (old) dnat('-D', old);
      dnat('-A', m);
      mappings.set(`${m.proto}/${m.ext}`, m);
      log('AddPortMapping', JSON.stringify(m));
      return reply(200, soap(action, ''));
    }
    if (action === 'DeletePortMapping') {
      const k = `${tag(body, 'NewProtocol')}/${tag(body, 'NewExternalPort')}`;
      if (mappings.has(k)) dnat('-D', mappings.get(k));
      log('DeletePortMapping', k, mappings.delete(k) ? 'removed' : 'not found');
      return reply(200, soap(action, ''));
    }
    if (action === 'GetExternalIPAddress') return reply(200, soap(action, '<NewExternalIPAddress>203.0.113.7</NewExternalIPAddress>'));
    log('unknown', req.method, req.url, action);
    reply(500, fault(401));
  })
  .listen(httpPort, ip, () => log(`fake IGD on ${ip} (SSDP 1900, HTTP ${httpPort})${timedOnly ? ', timed leases only' : ''}`));
