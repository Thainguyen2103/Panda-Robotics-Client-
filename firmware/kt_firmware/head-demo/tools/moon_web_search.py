"""Look up web evidence for Moon over its paired laptop connection."""

import http.client
import json
import os
import re
import unicodedata
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from decimal import Decimal
from email.utils import parsedate_to_datetime
from urllib.parse import urlencode, urlsplit
from urllib.request import Request, urlopen
from xml.etree import ElementTree

from moon_weather import KEY_FILE


SEARCH_PATH = '/api/search'
MAX_EVIDENCE = 1200
MAX_SOURCE_BYTES = 512 * 1024
PROVIDER_TIMEOUT = 3.6
VIETNAM = timezone(timedelta(hours=7))
VCB_TABLE = 'https://www.vietcombank.com.vn/vi-VN/KHCN/Cong-cu-tien-ich/Ty-gia'
VCB_FEED = 'https://portal.vietcombank.com.vn/Usercontrols/TVPortal.TyGia/pXML.aspx'
VCB_CURRENCY_NAMES = {
    'AUD': ('do la uc', 'australian dollar', 'australian dollars'),
    'CAD': ('do la canada', 'canadian dollar', 'canadian dollars'),
    'CHF': ('franc thuy si', 'frang thuy si', 'franc thuy sy', 'swiss franc', 'swiss francs'),
    'CNY': ('nhan dan te', 'te trung quoc', 'yuan', 'renminbi', 'rmb'),
    'DKK': ('krone dan mach', 'krona dan mach', 'danish krone', 'danish kroner'),
    'EUR': ('euro', 'euros'),
    'GBP': ('bang anh', 'pound sterling', 'british pound', 'british pounds'),
    'HKD': ('do la hong kong', 'hong kong dollar', 'hong kong dollars'),
    'INR': ('rupee an do', 'rupi an do', 'indian rupee', 'indian rupees'),
    'JPY': ('yen nhat', 'man nhat', 'sen nhat', 'japanese yen', 'yen'),
    'KRW': ('won han quoc', 'won han', 'korean won', 'won'),
    'KWD': ('dinar kuwait', 'kuwaiti dinar', 'kuwaiti dinars'),
    'MYR': ('ringgit malaysia', 'malaysian ringgit', 'ringgit'),
    'NOK': ('krone na uy', 'krona na uy', 'norwegian krone', 'norwegian kroner'),
    'RUB': ('rup nga', 'rup', 'ruble nga', 'rouble nga', 'ruble', 'rubles', 'russian ruble'),
    'SAR': ('riyal a rap xe ut', 'riyal saudi', 'rial saudi', 'saudi riyal', 'saudi riyals'),
    'SEK': ('krona thuy dien', 'krone thuy dien', 'swedish krona', 'swedish kronor'),
    'SGD': ('do la singapore', 'singapore dollar', 'singapore dollars'),
    'THB': ('baht thai lan', 'baht thai', 'bat thai', 'thai baht', 'baht'),
    'USD': ('do la my', 'do la', 'dollar', 'dollars', 'us dollar', 'us dollars'),
}
VCB_CURRENCIES = {name: code for code, names in VCB_CURRENCY_NAMES.items()
                  for name in (code.lower(), *names)}
CURRENCY = re.compile(r'\b(?:' + '|'.join(sorted(VCB_CURRENCIES, key=len, reverse=True)) + r')\b')
EXCHANGE = re.compile(r'\b(?:t[yi] gia|exchange rate|doi|sang|bao nhieu|vnd|quy doi|convert)\b')
OTHER_QUOTE = re.compile(r'\b(?:trung tam|central rate|cho den|black market|lien ngan hang|interbank|'
                         r'hom qua|yesterday|last (?:week|month|year)|lich su|historical|du bao|forecast|'
                         r'bidv|vietinbank|agribank|techcombank|acb|mbbank|hsbc|sacombank|'
                         r'do la (?:dai loan|new zealand)|taiwan dollar|new zealand dollar|nzd|twd)\b')
VCB_COLUMNS = (
    ('Buy', 'Mua tiền mặt', 'cash buying'),
    ('Transfer', 'Mua chuyển khoản', 'transfer buying'),
    ('Sell', 'Bán', 'selling'),
)


@dataclass(frozen=True)
class Source:
    title: str
    url: str
    publisher: str
    date: str
    excerpt: str = ''


def one_line(value, limit):
    return ' '.join(value.split())[:limit] if isinstance(value, str) else ''


def web_url(value):
    if not isinstance(value, str) or any(ch.isspace() for ch in value):
        return False
    try:
        url = urlsplit(value)
        return url.scheme in ('http', 'https') and bool(url.hostname) and url.username is None
    except ValueError:
        return False


def provider_response(base, parameters, headers=None):
    url = f'{base}?{urlencode(parameters)}' if parameters else base
    request = Request(url, headers=headers or {})
    with urlopen(request, timeout=PROVIDER_TIMEOUT) as response:
        body = response.read(MAX_SOURCE_BYTES + 1)
    if len(body) > MAX_SOURCE_BYTES:
        raise ValueError('Phản hồi tìm kiếm quá lớn')
    return body


def news_date(value):
    try:
        date = parsedate_to_datetime(value)
        if date.tzinfo:
            date = date.astimezone(VIETNAM)
        return date.date().isoformat()
    except (ValueError, TypeError, OverflowError):
        return ''


def google_news(query):
    data = provider_response('https://news.google.com/rss/search',
                             {'q': f'{query} when:7d', 'hl': 'vi', 'gl': 'VN', 'ceid': 'VN:vi'})
    for item in ElementTree.fromstring(data).findall('./channel/item'):
        title, url = one_line(item.findtext('title'), 140), item.findtext('link') or ''
        date = news_date(item.findtext('pubDate'))
        publisher = one_line(item.findtext('source'), 55)
        if title and date and web_url(url):
            suffix = f' - {publisher}'
            if publisher and title.endswith(suffix):
                title = title[:-len(suffix)]
            yield Source(title, url, publisher, date)


def brave_context(query, key):
    data = json.loads(provider_response('https://api.search.brave.com/res/v1/llm/context', {
        'q': query, 'search_lang': 'vi', 'country': 'VN', 'count': 8, 'freshness': 'pm',
        'maximum_number_of_urls': 3, 'maximum_number_of_tokens': 1024,
    }, {'X-Subscription-Token': key, 'Accept': 'application/json'}))
    metadata = data.get('sources', {})
    for article in data.get('grounding', {}).get('generic', []):
        url = article.get('url')
        title = one_line(article.get('title'), 140)
        if title and web_url(url):
            details = metadata.get(url, {})
            dates = details.get('age') or []
            snippet = next(iter(article.get('snippets') or []), '')
            yield Source(title, url, one_line(details.get('hostname') or urlsplit(url).hostname, 55),
                         one_line(dates[1], 10) if len(dates) > 1 else '', one_line(snippet, 175))


def vietcombank_currency(query):
    plain = unicodedata.normalize('NFKD', query.casefold().replace('đ', 'd'))
    plain = re.sub(r'[^a-z0-9]+', ' ', plain.encode('ascii', 'ignore').decode('ascii'))
    if not EXCHANGE.search(plain) or OTHER_QUOTE.search(plain):
        return None
    currencies = {VCB_CURRENCIES[match.group()] for match in CURRENCY.finditer(plain)}
    if len(currencies) != 1:
        return None
    code = currencies.pop()
    # An explicit FX pair must be between this currency and VND.
    pairs = re.findall(r'\b([a-z]{3})\s*/\s*([a-z]{3})\b', query.casefold())
    if any({left, right} != {code.lower(), 'vnd'} for left, right in pairs):
        return None
    return code


def vietcombank_quote(code):
    table = ElementTree.fromstring(provider_response(VCB_FEED, None))
    published = datetime.strptime(table.findtext('DateTime') or '', '%m/%d/%Y %I:%M:%S %p').replace(tzinfo=VIETNAM)
    if not -timedelta(minutes=5) <= datetime.now(VIETNAM) - published <= timedelta(days=4):
        raise ValueError('Bảng tỷ giá Vietcombank chưa đủ mới')
    row = next((item for item in table.findall('Exrate') if item.get('CurrencyCode') == code), None)
    if row is None:
        raise ValueError(f'Chưa có dòng {code} trong bảng tỷ giá Vietcombank')
    title = [f'{code}/VND']
    rates = []
    has_rate = False
    for field, label, direction in VCB_COLUMNS:
        raw = row.get(field, '').strip().replace(',', '')
        if re.fullmatch(r'[0-9]+(?:\.[0-9]{1,2})?', raw) and Decimal(raw) > 0:
            amount = Decimal(raw)
            rendered = f'{amount:,.2f}'.removesuffix('.00').translate(str.maketrans(',.', '.,'))
            title.append(f'{label} {rendered}')
            rates.append(f'{direction} {amount}')
            has_rate = True
        else:
            title.append(f'{label} —')
            rates.append(f'{direction} not quoted')
    if not has_rate:
        raise ValueError(f'Bảng tỷ giá Vietcombank chưa có mức giá cho {code}')
    quote = (f'Latest Vietcombank bank quote per 1 {code} in VND: {", ".join(rates)}. '
             'Quote time is Vietnam time. Name Vietcombank, distinguish buying from selling, '
             'and do not guess a missing rate.')
    return Source(' · '.join(title), VCB_TABLE, 'Vietcombank', published.strftime('%H:%M %d/%m/%Y'), quote)


def lookup(query):
    if code := vietcombank_currency(query):
        return 'Vietcombank', [vietcombank_quote(code)]
    key = os.environ.get('BRAVE_SEARCH_API_KEY', '').strip()
    provider = 'Brave Search' if key else 'Google News RSS'
    articles = brave_context(query, key) if key else google_news(query)
    sources = []
    for article in articles:
        if all(article.url != source.url for source in sources):
            sources.append(article)
            if len(sources) == 3:
                break
    return provider, sources


def evidence_for(provider, sources):
    if not sources:
        return b'', []
    header = f'Retrieval: {provider}. Source data follows.'
    if provider == 'Google News RSS':
        header += ' These are headlines only.'
    evidence = header.encode('utf-8')
    included = []
    for source in sources:
        fields = (source.title, source.publisher, source.date, source.excerpt)
        row = f'\n[{len(included) + 1}] ' + ' | '.join(part for part in fields if part)
        encoded = row.encode('utf-8')
        if len(evidence) + len(encoded) > MAX_EVIDENCE:
            break
        evidence += encoded
        included.append(source)
    return evidence if included else b'', included


class LaptopSearch:
    def __init__(self, host, key_file=KEY_FILE, port=8766):
        self.host = host
        self.port = port
        self.key_file = key_file

    def request(self, method, body=None):
        key = self.key_file.read_text(encoding='ascii').strip()
        if len(key) != 32 or any(ch not in '0123456789abcdef' for ch in key):
            raise ValueError('Moon cần ghép khóa laptop qua USB')
        connection = http.client.HTTPConnection(self.host, self.port, timeout=1.5)
        try:
            connection.request(method, SEARCH_PATH, body, headers={
                'X-Moon-Emotion-Key': key, 'Content-Type': 'application/octet-stream',
            })
            response = connection.getresponse()
            return response.status, response.read(325)
        finally:
            connection.close()

    def query(self, ticket):
        status, data = self.request('GET')
        if status == 204 or (status == 200 and data[:4] != ticket.to_bytes(4, 'little')):
            return ''
        if status != 200 or not 5 <= len(data) <= 324:
            raise ValueError(f'Moon không gửi được truy vấn (HTTP {status})')
        return ' '.join(data[4:].decode('utf-8').split())

    def submit(self, ticket, evidence):
        status, _ = self.request('POST', ticket.to_bytes(4, 'little') + evidence)
        if status not in (204, 409):
            raise ValueError(f'Moon chưa nhận được kết quả (HTTP {status})')
        return status == 204
